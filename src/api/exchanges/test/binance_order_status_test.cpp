#include <gtest/gtest.h>

#include <string_view>

#include "binance-order-status.hpp"
#include "binance-schema.hpp"
#include "cct_vector.hpp"
#include "currencycode.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "read-json.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"
#include "tradeside.hpp"

namespace cct::api {

namespace {
using Trade = schema::binance::V3NewOrderFills;

Trade MakeTrade(std::string_view price, std::string_view qty, std::string_view commission, CurrencyCode feeCurrency) {
  Trade trade;
  trade.price = MonetaryAmount(price);
  trade.qty = MonetaryAmount(qty);
  trade.commission = MonetaryAmount(commission);
  trade.commissionAsset = feeCurrency;
  return trade;
}

template <class T>
T ParseJson(std::string_view jsonStr) {
  static constexpr json::opts_ex kOpts{{.error_on_unknown_keys = false, .minified = true}, /*raw_string*/ true};
  T ret;
  EXPECT_FALSE(ReadJson<kOpts>(jsonStr, "binance order", ret));
  return ret;
}

constexpr Market kMarket{"SOL", "USDT"};
const TradeContext kBuy{kMarket, TradeSide::buy};
const TradeContext kSell{kMarket, TradeSide::sell};
}  // namespace

TEST(BinanceOrderStatusTest, ClosedStatuses) {
  for (const std::string_view status : {"FILLED", "CANCELED", "REJECTED", "EXPIRED", "EXPIRED_IN_MATCH"}) {
    EXPECT_TRUE(IsBinanceOrderClosed(status)) << status;
  }
  // An unknown status should not be mistaken for a closed order
  for (const std::string_view status : {"NEW", "PARTIALLY_FILLED", "PENDING_NEW", "PENDING_CANCEL", "", "OTHER"}) {
    EXPECT_FALSE(IsBinanceOrderClosed(status)) << status;
  }
}

TEST(BinanceOrderStatusTest, NoTrade) {
  EXPECT_EQ(ComputeBinanceTradedAmounts(kBuy, {}, MonetaryAmount(), MonetaryAmount()), TradedAmounts("USDT", "SOL"));
  EXPECT_EQ(ComputeBinanceTradedAmounts(kSell, {}, MonetaryAmount(), MonetaryAmount()), TradedAmounts("SOL", "USDT"));
}

TEST(BinanceOrderStatusTest, FeeIsDeducedFromReceivedAmount) {
  const vector<Trade> buyTrades{MakeTrade("100", "2", "0.002", "SOL"), MakeTrade("110", "1", "0.001", "SOL")};
  EXPECT_EQ(ComputeBinanceTradedAmounts(kBuy, buyTrades, MonetaryAmount("3"), MonetaryAmount("310")),
            TradedAmounts(MonetaryAmount("310USDT"), MonetaryAmount("2.997SOL")));

  const vector<Trade> sellTrades{MakeTrade("100", "2", "0.2", "USDT")};
  EXPECT_EQ(ComputeBinanceTradedAmounts(kSell, sellTrades, MonetaryAmount("2"), MonetaryAmount("200")),
            TradedAmounts(MonetaryAmount("2SOL"), MonetaryAmount("199.8USDT")));
}

TEST(BinanceOrderStatusTest, FeePaidWithAnotherCurrencyIsIgnored) {
  const vector<Trade> trades{MakeTrade("100", "2", "0.0003", "BNB")};
  EXPECT_EQ(ComputeBinanceTradedAmounts(kBuy, trades, MonetaryAmount("2"), MonetaryAmount("200")),
            TradedAmounts(MonetaryAmount("200USDT"), MonetaryAmount("2SOL")));
}

// Otherwise the amounts of a closed order would be lost
TEST(BinanceOrderStatusTest, MissingTradesAreComputedFromOrder) {
  const vector<Trade> trades{MakeTrade("100", "2", "0.2", "USDT")};
  EXPECT_EQ(ComputeBinanceTradedAmounts(kSell, trades, MonetaryAmount("5"), MonetaryAmount("497")),
            TradedAmounts(MonetaryAmount("5SOL"), MonetaryAmount("496.8USDT")));
  EXPECT_EQ(ComputeBinanceTradedAmounts(kBuy, {}, MonetaryAmount("5"), MonetaryAmount("497")),
            TradedAmounts(MonetaryAmount("497USDT"), MonetaryAmount("5SOL")));
}

// Not enough liquidity: the matched part should not be lost
TEST(BinanceOrderStatusTest, PartiallyMatchedMarketOrder) {
  const auto order = ParseJson<schema::binance::V3NewOrder>(
      R"({"symbol":"SOLUSDT","orderId":28,"transactTime":1507725176595,"price":"0.00000000","origQty":"100.00000000","executedQty":"60.00000000","cummulativeQuoteQty":"6000.00000000","status":"EXPIRED","type":"MARKET","side":"BUY","fills":[{"price":"100.00000000","qty":"60.00000000","commission":"0.06000000","commissionAsset":"SOL","tradeId":56}]})");

  EXPECT_FALSE(order.code.has_value());
  EXPECT_EQ(order.orderId, 28U);
  EXPECT_TRUE(IsBinanceOrderClosed(order.status));
  EXPECT_EQ(ComputeBinanceTradedAmounts(kBuy, order.fills, order.executedQty, order.cummulativeQuoteQty),
            TradedAmounts(MonetaryAmount("6000USDT"), MonetaryAmount("59.94SOL")));
}

TEST(BinanceOrderStatusTest, PartiallyMatchedOpenedOrder) {
  const auto order = ParseJson<schema::binance::V3GetOrder>(
      R"({"symbol":"SOLUSDT","orderId":28,"price":"100.00000000","origQty":"10.00000000","executedQty":"9.00000000","cummulativeQuoteQty":"900.00000000","status":"PARTIALLY_FILLED","type":"LIMIT","side":"BUY","time":1499827319559})");

  EXPECT_FALSE(IsBinanceOrderClosed(order.status));
  EXPECT_EQ(order.executedQty, MonetaryAmount("9"));
  EXPECT_EQ(order.cummulativeQuoteQty, MonetaryAmount("900"));
}

// Errors were not detected: the order looked like an opened one, with an invalid identifier
TEST(BinanceOrderStatusTest, ErrorsAreDetected) {
  const auto newOrder = ParseJson<schema::binance::V3NewOrder>(
      R"({"code":-2010,"msg":"Account has insufficient balance for requested action."})");
  EXPECT_EQ(newOrder.code, -2010);
  EXPECT_EQ(newOrder.orderId, 0U);

  const auto order = ParseJson<schema::binance::V3GetOrder>(R"({"code":-2013,"msg":"Order does not exist."})");
  EXPECT_EQ(order.code, -2013);
  EXPECT_EQ(order.msg, "Order does not exist.");
}

}  // namespace cct::api
