#include <gtest/gtest.h>

#include <map>

#include "apikey.hpp"
#include "apikeysprovider.hpp"
#include "cct_exception.hpp"
#include "cct_string.hpp"
#include "coincenterinfo.hpp"
#include "commonapi.hpp"
#include "default-data-dir.hpp"
#include "exchangename.hpp"
#include "exchangeprivateapi.hpp"
#include "exchangeprivateapitypes.hpp"
#include "fiatconverter.hpp"
#include "kucoinprivateapi.hpp"
#include "kucoinpublicapi.hpp"
#include "loadconfiguration.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "opened-order.hpp"
#include "ordersconstraints.hpp"
#include "reader.hpp"
#include "runmodes.hpp"
#include "timedef.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"
#include "tradeside.hpp"

namespace cct::api {

class KucoinPrivateOrdersTest : public ::testing::Test {
 protected:
  void setOverridenQueryResponses(const std::map<string, string>& queryResponses) {
    exchangePrivateImpl._httpClient.setOverridenQueryResponses(queryResponses);
  }

  LoadConfiguration loadConfig{kDefaultDataDir, LoadConfiguration::ExchangeConfigFileType::kTest};
  CoincenterInfo coincenterInfo{settings::RunMode::kQueryResponseOverriden, loadConfig};
  // max to avoid real Fiat converter queries
  FiatConverter fiatConverter{coincenterInfo, Duration::max(), Reader(), Reader()};
  CommonAPI commonAPI{coincenterInfo, Duration::max()};
  KucoinPublic exchangePublic{coincenterInfo, fiatConverter, commonAPI};
  APIKeysProvider apiKeysProvider{coincenterInfo.dataDir(), coincenterInfo.getRunMode()};
  ExchangeName exchangeName{exchangePublic.exchangeNameEnum(),
                            apiKeysProvider.getKeyNames(exchangePublic.exchangeNameEnum()).front()};
  const APIKey& testKey = apiKeysProvider.get(exchangeName);
  KucoinPrivate exchangePrivateImpl{coincenterInfo, exchangePublic, testKey};
  ExchangePrivate& exchangePrivate{exchangePrivateImpl};

  TradeContext tradeContext{Market("ETH", "USDT"), TradeSide::buy};
};

TEST_F(KucoinPrivateOrdersTest, VolumeIsInBaseCurrency) {
  setOverridenQueryResponses(
      {{"/api/v1/orders?status=active&tradeType=TRADE",
        R"({"code":"200000","data":{"items":[{"symbol":"ETH-USDT","createdAt":1717000000000,"id":"ID1","dealSize":"0.5","price":"3000","size":"2","side":"buy"}]}})"}});

  const OpenedOrderVector openedOrders = exchangePrivate.queryOpenedOrders();

  ASSERT_EQ(openedOrders.size(), 1U);

  const OpenedOrder& openedOrder = openedOrders.front();
  EXPECT_EQ(openedOrder.id(), "ID1");
  EXPECT_EQ(openedOrder.market(), Market("ETH", "USDT"));
  EXPECT_EQ(openedOrder.originalVolume(), MonetaryAmount("2ETH"));
  EXPECT_EQ(openedOrder.matchedVolume(), MonetaryAmount("0.5ETH"));
  EXPECT_EQ(openedOrder.price(), MonetaryAmount("3000USDT"));
}

TEST_F(KucoinPrivateOrdersTest, OrderInfo) {
  setOverridenQueryResponses(
      {{"/api/v1/orders/ID1",
        R"({"code":"200000","data":{"size":"2","dealSize":"0.5","dealFunds":"1500","isActive":true}})"}});

  const OrderInfo orderInfo = exchangePrivate.queryOrderInfo("ID1", tradeContext);

  EXPECT_FALSE(orderInfo.isClosed);
  EXPECT_EQ(orderInfo.tradedAmounts, TradedAmounts(MonetaryAmount("1500USDT"), MonetaryAmount("0.5ETH")));
}

TEST_F(KucoinPrivateOrdersTest, FailedStatusQueryIsNotAClosedOrder) {
  setOverridenQueryResponses({{"/api/v1/orders/ID1", R"({"code":"429000","msg":"Too Many Requests"})"}});

  EXPECT_THROW(exchangePrivate.queryOrderInfo("ID1", tradeContext), exception);
}

}  // namespace cct::api
