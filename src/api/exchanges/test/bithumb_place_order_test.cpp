#include <gtest/gtest.h>

#include <map>

#include "apikey.hpp"
#include "apikeysprovider.hpp"
#include "bithumbprivateapi.hpp"
#include "bithumbpublicapi.hpp"
#include "cct_string.hpp"
#include "coincenterinfo.hpp"
#include "default-data-dir.hpp"
#include "exchangename.hpp"
#include "fiatconverter.hpp"
#include "loadconfiguration.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "orderid.hpp"
#include "runmodes.hpp"
#include "timedef.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"
#include "tradeoptions.hpp"
#include "tradeside.hpp"

namespace cct::api {
class BithumbPrivateAPIPlaceOrderTest : public ::testing::Test {
 protected:
  PlaceOrderInfo placeOrder(MonetaryAmount volume, MonetaryAmount price, TradeSide tradeSide) {
    Market market{volume.currencyCode(), price.currencyCode()};
    TradeContext tradeContext{market, tradeSide};
    TradeOptions tradeOptions;
    TradeInfo tradeInfo{tradeContext, tradeOptions};

    return exchangePrivate.placeOrder(from, volume, price, tradeInfo);
  }

  OrderInfo queryOrderInfo(OrderIdView orderId, const TradeContext& tradeContext) {
    return exchangePrivate.queryOrderInfo(orderId, tradeContext);
  }

  void setOverridenQueryResponses(const std::map<string, string>& queryResponses) {
    exchangePrivate._httpClient.setOverridenQueryResponses(queryResponses);
  }

  settings::RunMode runMode = settings::RunMode::kQueryResponseOverriden;
  LoadConfiguration loadConfig{kDefaultDataDir, LoadConfiguration::ExchangeConfigFileType::kTest};
  CoincenterInfo coincenterInfo{runMode, loadConfig};
  // max to avoid real Fiat converter queries
  FiatConverter fiatConverter{coincenterInfo, Duration::max(), Reader(), Reader()};
  CommonAPI commonAPI{coincenterInfo, Duration::max()};
  BithumbPublic exchangePublic{coincenterInfo, fiatConverter, commonAPI};
  APIKeysProvider apiKeysProvider{coincenterInfo.dataDir(), coincenterInfo.getRunMode()};
  ExchangeName exchangeName{exchangePublic.exchangeNameEnum(),
                            apiKeysProvider.getKeyNames(exchangePublic.exchangeNameEnum()).front()};
  const APIKey& testKey = apiKeysProvider.get(exchangeName);
  BithumbPrivate exchangePrivate{coincenterInfo, exchangePublic, testKey};

  MonetaryAmount from;
};

TEST_F(BithumbPrivateAPIPlaceOrderTest, PlaceOrderShortenDecimals) {
  setOverridenQueryResponses(
      {/// Place order, with high number of decimals
       {"/trade/"
        "place?endpoint=%2Ftrade%2Fplace&order_currency=ETH&payment_currency=EUR&type=ask&price=1500&units=2.000001",
        R"({"status":"5600","message":"수량은 소수점 4자"})"},
       /// Replace order with decimals correctly truncated
       {"/trade/"
        "place?endpoint=%2Ftrade%2Fplace&order_currency=ETH&payment_currency=EUR&type=ask&price=1500&units=2",
        R"({"status":"0000","order_id":"ID0001"})"},
       /// Query once order info, order not matched
       {"/info/orders?endpoint=%2Finfo%2Forders&order_currency=ETH&payment_currency=EUR&type=ask&order_id=ID0001",
        R"({"status":"0000","data":[{"order_id":"ID0001"}]})"}});

  PlaceOrderInfo placeOrderInfo = placeOrder(MonetaryAmount("2.000001ETH"), MonetaryAmount("1500EUR"), TradeSide::sell);
  EXPECT_EQ(placeOrderInfo.orderId, "ID0001");
}

// The order is placed, its id should not be lost if its status cannot be queried just after
TEST_F(BithumbPrivateAPIPlaceOrderTest, OrderIdIsKeptIfStatusQueryFails) {
  setOverridenQueryResponses(
      {{"/trade/place?endpoint=%2Ftrade%2Fplace&order_currency=ETH&payment_currency=EUR&type=ask&price=1500&units=2",
        R"({"status":"0000","order_id":"ID0001"})"}});

  PlaceOrderInfo placeOrderInfo = placeOrder(MonetaryAmount("2ETH"), MonetaryAmount("1500EUR"), TradeSide::sell);
  EXPECT_EQ(placeOrderInfo.orderId, "ID0001");
  EXPECT_FALSE(placeOrderInfo.isClosed());
}

// The matched part should be known before the order is closed
TEST_F(BithumbPrivateAPIPlaceOrderTest, MatchedPartOfOpenedOrder) {
  setOverridenQueryResponses(
      {{"/info/orders?endpoint=%2Finfo%2Forders&order_currency=ETH&payment_currency=EUR&type=ask&order_id=ID0001",
        R"({"status":"0000","data":[{"order_id":"ID0001","units":"2","units_remaining":"0.5","price":"1500"}]})"},
       {"/info/"
        "order_detail?endpoint=%2Finfo%2Forder_detail&order_currency=ETH&payment_currency=EUR&order_id=ID0001",
        R"({"status":"0000","data":{"contract":[{"units":"1","price":"1500","fee":"1.5","fee_currency":"EUR"},{"units":"0.5","price":"1500","fee":"0.75","fee_currency":"EUR"}]}})"}});

  const OrderInfo orderInfo = queryOrderInfo("ID0001", TradeContext{Market{"ETH", "EUR"}, TradeSide::sell});

  EXPECT_FALSE(orderInfo.isClosed);
  EXPECT_EQ(orderInfo.tradedAmounts, TradedAmounts(MonetaryAmount("1.5ETH"), MonetaryAmount("2247.75EUR")));
}

// Details are not available before the first match, they should not be queried
TEST_F(BithumbPrivateAPIPlaceOrderTest, OpenedOrderWithoutMatch) {
  setOverridenQueryResponses(
      {{"/info/orders?endpoint=%2Finfo%2Forders&order_currency=ETH&payment_currency=EUR&type=ask&order_id=ID0001",
        R"({"status":"0000","data":[{"order_id":"ID0001","units":"2","units_remaining":"2","price":"1500"}]})"}});

  const OrderInfo orderInfo = queryOrderInfo("ID0001", TradeContext{Market{"ETH", "EUR"}, TradeSide::sell});

  EXPECT_FALSE(orderInfo.isClosed);
  EXPECT_EQ(orderInfo.tradedAmounts, TradedAmounts("ETH", "EUR"));
}

TEST_F(BithumbPrivateAPIPlaceOrderTest, NoPlaceOrderTooSmallAmount) {
  setOverridenQueryResponses(
      {/// Place order, with high number of decimals
       {"/trade/"
        "place?endpoint=%2Ftrade%2Fplace&order_currency=ETH&payment_currency=EUR&type=ask&price=1500&units=0.000001",
        R"({"status":"5600","message":"수량은 소수점 4자"})"}});

  PlaceOrderInfo placeOrderInfo = placeOrder(MonetaryAmount("0.000001ETH"), MonetaryAmount("1500EUR"), TradeSide::sell);
  EXPECT_EQ(placeOrderInfo.orderId, "UndefinedId");
}
}  // namespace cct::api