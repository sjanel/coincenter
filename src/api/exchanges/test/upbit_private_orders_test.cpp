#include <gtest/gtest.h>

#include <chrono>
#include <map>

#include "apikey.hpp"
#include "apikeysprovider.hpp"
#include "cct_exception.hpp"
#include "cct_string.hpp"
#include "closed-order.hpp"
#include "coincenterinfo.hpp"
#include "commonapi.hpp"
#include "default-data-dir.hpp"
#include "exchangename.hpp"
#include "exchangeprivateapi.hpp"
#include "exchangeprivateapitypes.hpp"
#include "fiatconverter.hpp"
#include "loadconfiguration.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "ordersconstraints.hpp"
#include "priceoptions.hpp"
#include "priceoptionsdef.hpp"
#include "reader.hpp"
#include "runmodes.hpp"
#include "timedef.hpp"
#include "tradedamounts.hpp"
#include "tradedefinitions.hpp"
#include "tradeinfo.hpp"
#include "tradeoptions.hpp"
#include "tradeside.hpp"
#include "upbitprivateapi.hpp"
#include "upbitpublicapi.hpp"

namespace cct::api {

class UpbitPrivateOrdersTest : public ::testing::Test {
 protected:
  void setOverridenQueryResponses(const std::map<string, string>& queryResponses) {
    exchangePrivateImpl._httpClient.setOverridenQueryResponses(queryResponses);
  }

  LoadConfiguration loadConfig{kDefaultDataDir, LoadConfiguration::ExchangeConfigFileType::kTest};
  CoincenterInfo coincenterInfo{settings::RunMode::kQueryResponseOverriden, loadConfig};
  // max to avoid real Fiat converter queries
  FiatConverter fiatConverter{coincenterInfo, Duration::max(), Reader(), Reader()};
  CommonAPI commonAPI{coincenterInfo, Duration::max()};
  UpbitPublic exchangePublic{coincenterInfo, fiatConverter, commonAPI};
  APIKeysProvider apiKeysProvider{coincenterInfo.dataDir(), coincenterInfo.getRunMode()};
  ExchangeName exchangeName{exchangePublic.exchangeNameEnum(),
                            apiKeysProvider.getKeyNames(exchangePublic.exchangeNameEnum()).front()};
  const APIKey& testKey = apiKeysProvider.get(exchangeName);
  UpbitPrivate exchangePrivateImpl{coincenterInfo, exchangePublic, testKey};
  ExchangePrivate& exchangePrivate{exchangePrivateImpl};

  TradeContext tradeContext{Market("ETH", "KRW"), TradeSide::sell};
  TradeInfo takerTradeInfo{tradeContext, TradeOptions(PriceOptions(PriceStrategy::taker), TradeTimeoutAction::cancel,
                                                      TradeMode::real, seconds(30))};
};

// The price of market sells is null, and times are given in the Korean time zone.
TEST_F(UpbitPrivateOrdersTest, ClosedOrdersWithoutPriceAreNotIgnored) {
  setOverridenQueryResponses(
      {{"/v1/orders/closed?state=done&limit=1000",
        R"([{"uuid":"market-sell","market":"KRW-ETH","created_at":"2024-06-01T13:48:09+09:00","side":"ask","price":null,"executed_volume":"2","remaining_volume":"0"},)"
        R"({"uuid":"limit-buy","market":"KRW-ETH","created_at":"2024-06-01T08:00:00+09:00","side":"bid","price":"5000000","executed_volume":"1.5","remaining_volume":"0"}])"}});

  const ClosedOrderVector closedOrders = exchangePrivate.queryClosedOrders();

  ASSERT_EQ(closedOrders.size(), 2U);

  const ClosedOrder& limitBuy = closedOrders.front();
  const ClosedOrder& marketSell = closedOrders.back();

  EXPECT_EQ(limitBuy.id(), "limit-buy");
  EXPECT_EQ(limitBuy.price(), MonetaryAmount("5000000KRW"));
  EXPECT_EQ(limitBuy.placedTime(),
            TimePoint(std::chrono::sys_days{std::chrono::year{2024} / 5 / 31} + std::chrono::hours{23}));

  EXPECT_EQ(marketSell.id(), "market-sell");
  EXPECT_EQ(marketSell.side(), TradeSide::sell);
  EXPECT_EQ(marketSell.price(), MonetaryAmount("0KRW"));
  EXPECT_EQ(marketSell.matchedVolume(), MonetaryAmount("2ETH"));
  EXPECT_EQ(marketSell.placedTime(), TimePoint(std::chrono::sys_days{std::chrono::year{2024} / 6 / 1} +
                                               std::chrono::hours{4} + std::chrono::minutes{48} + seconds{9}));
}

TEST_F(UpbitPrivateOrdersTest, FailedStatusQueryIsNotAClosedOrder) {
  setOverridenQueryResponses(
      {{"/v1/order?uuid=ID1", R"({"error":{"name":"server_error","message":"under maintenance"}})"}});

  EXPECT_THROW(exchangePrivate.queryOrderInfo("ID1", tradeContext), exception);
}

TEST_F(UpbitPrivateOrdersTest, UnknownStateIsNotAClosedOrder) {
  setOverridenQueryResponses({{"/v1/order?uuid=ID1", R"({"uuid":"ID1","state":"new_state"})"}});

  EXPECT_FALSE(exchangePrivate.queryOrderInfo("ID1", tradeContext).isClosed);
}

TEST_F(UpbitPrivateOrdersTest, OrderIdIsKeptIfStatusQueryFailsAfterPlacement) {
  setOverridenQueryResponses(
      {{"/v1/orders?market=KRW-ETH&side=ask&ord_type=market&volume=2", R"({"uuid":"ID1","state":"wait"})"}});

  const PlaceOrderInfo placeOrderInfo = exchangePrivate.placeOrder(MonetaryAmount("2ETH"), MonetaryAmount("2ETH"),
                                                                   MonetaryAmount("5000000KRW"), takerTradeInfo);

  EXPECT_EQ(placeOrderInfo.orderId, "ID1");
  EXPECT_FALSE(placeOrderInfo.isClosed());
  EXPECT_EQ(placeOrderInfo.tradedAmounts(), TradedAmounts(MonetaryAmount("0ETH"), MonetaryAmount("0KRW")));
}

TEST_F(UpbitPrivateOrdersTest, PlacedMarketOrderIsMatched) {
  setOverridenQueryResponses(
      {{"/v1/orders?market=KRW-ETH&side=ask&ord_type=market&volume=2", R"({"uuid":"ID1","state":"wait"})"},
       {"/v1/order?uuid=ID1",
        R"({"uuid":"ID1","state":"done","paid_fee":"5000","trades":[{"volume":"2","price":"5000000","funds":"10000000"}]})"}});

  const PlaceOrderInfo placeOrderInfo = exchangePrivate.placeOrder(MonetaryAmount("2ETH"), MonetaryAmount("2ETH"),
                                                                   MonetaryAmount("5000000KRW"), takerTradeInfo);

  EXPECT_EQ(placeOrderInfo.orderId, "ID1");
  EXPECT_TRUE(placeOrderInfo.isClosed());
  EXPECT_EQ(placeOrderInfo.tradedAmounts(), TradedAmounts(MonetaryAmount("2ETH"), MonetaryAmount("9995000KRW")));
}

TEST_F(UpbitPrivateOrdersTest, CancelReturnsTheMatchedPart) {
  // Same path for the cancel and the status
  setOverridenQueryResponses(
      {{"/v1/order?uuid=ID1",
        R"({"uuid":"ID1","state":"cancel","paid_fee":"0","trades":[{"volume":"1","price":"5000000","funds":"5000000"}]})"}});

  const OrderInfo orderInfo = exchangePrivate.cancelOrder("ID1", tradeContext);

  EXPECT_TRUE(orderInfo.isClosed);
  EXPECT_EQ(orderInfo.tradedAmounts, TradedAmounts(MonetaryAmount("1ETH"), MonetaryAmount("5000000KRW")));
}

}  // namespace cct::api
