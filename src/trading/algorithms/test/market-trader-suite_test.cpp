#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <memory>
#include <string_view>
#include <utility>

#include "abstract-market-trader.hpp"
#include "exchange-config.hpp"
#include "market-data-view.hpp"
#include "market-order-book-vector.hpp"
#include "market-trader-engine-state.hpp"
#include "market-trader-engine.hpp"
#include "market-trader-factory.hpp"
#include "market.hpp"
#include "marketorderbook.hpp"
#include "mean-reversion-trader.hpp"
#include "monetaryamount.hpp"
#include "order-book-line.hpp"
#include "priceoptionsdef.hpp"
#include "public-trade-vector.hpp"
#include "rsi-trader.hpp"
#include "timedef.hpp"
#include "trade-range-stats.hpp"
#include "trader-command.hpp"
#include "tradeside.hpp"
#include "volumeandpricenbdecimals.hpp"

namespace cct {

namespace {
// Builds a simple two-sided order book centered on 'mid' EUR with deep liquidity on each side,
// so a small taker/nibble order fully matches.
MarketOrderBook MakeOrderBook(TimePoint ts, double mid) {
  const MonetaryAmount askPrice(mid + 0.5, "EUR");
  const MonetaryAmount bidPrice(mid - 0.5, "EUR");
  const MonetaryAmount volume(1000, "SOL");
  return MarketOrderBook(ts, askPrice, volume, bidPrice, volume, VolAndPriNbDecimals{2, 2});
}

// Builds an order book with lines on a single side only.
MarketOrderBook MakeOneSidedOrderBook(TimePoint ts, Market market, OrderBookLine::Type type) {
  MarketOrderBookLines lines;
  lines.push(MonetaryAmount(10, market.base()), MonetaryAmount(100, market.quote()), type);
  lines.push(MonetaryAmount(10, market.base()), MonetaryAmount(101, market.quote()), type);
  return MarketOrderBook(ts, market, lines);
}

// Market trader that always returns the same command, and counts its number of turns.
class ConstantCommandMarketTrader : public AbstractMarketTrader {
 public:
  ConstantCommandMarketTrader(const MarketTraderEngineState& marketTraderEngineState, TraderCommand command)
      : AbstractMarketTrader("constant-command", marketTraderEngineState), _command(command) {}

  TraderCommand trade([[maybe_unused]] const MarketDataView& marketDataView) override {
    ++nbTurns;
    return _command;
  }

  int nbTurns{};

 private:
  TraderCommand _command;
};

class MarketTraderSuiteTest : public ::testing::Test {
 protected:
  schema::ExchangeConfig exchangeConfig;  // default config => zero trade fees
  Market market{"SOL", "EUR"};
  MarketTraderFactory factory;
  TimePoint t0{Clock::now()};

  // Order books that miss at least one limit price. The empty one is what a failed query returns.
  [[nodiscard]] MarketOrderBookVector makeUntradableOrderBooks(TimePoint ts) const {
    MarketOrderBookVector orderBooks;
    orderBooks.push_back(MarketOrderBook(ts, market, {}));
    orderBooks.push_back(MakeOneSidedOrderBook(ts + std::chrono::seconds(1), market, OrderBookLine::Type::kBid));
    orderBooks.push_back(MakeOneSidedOrderBook(ts + std::chrono::seconds(2), market, OrderBookLine::Type::kAsk));
    return orderBooks;
  }
};

}  // namespace

// Regression test: a taker BUY used to add a quote amount to the base balance, throwing
// "Addition is only possible on amounts with same currency". buy-and-hold issues a taker buy.
TEST_F(MarketTraderSuiteTest, TakerBuyDoesNotMixCurrenciesAndAcquiresBase) {
  MarketTraderEngine engine(exchangeConfig, market, MonetaryAmount("0SOL"), MonetaryAmount("1000EUR"));
  engine.registerMarketTrader(factory.construct("buy-and-hold", engine.marketTraderEngineState()));

  MarketOrderBookVector orderBooks;
  orderBooks.push_back(MakeOrderBook(t0, 100.0));
  orderBooks.push_back(MakeOrderBook(t0 + std::chrono::seconds(2), 101.0));

  ASSERT_NO_THROW(engine.tradeRange(std::move(orderBooks), PublicTradeVector{}));

  const auto& state = engine.marketTraderEngineState();
  EXPECT_GT(state.availableBaseAmount(), MonetaryAmount("0SOL"));
  EXPECT_LT(state.availableQuoteAmount(), MonetaryAmount("1000EUR"));
  EXPECT_NO_THROW((void)engine.finalizeAndComputeResult());
}

// Grid buys a slice when the price drops one step and sells a slice when it rises one step.
TEST_F(MarketTraderSuiteTest, GridBuysOnDipSellsOnRise) {
  MarketTraderEngine engine(exchangeConfig, market, MonetaryAmount("10SOL"), MonetaryAmount("1000EUR"));
  engine.registerMarketTrader(factory.construct("grid", engine.marketTraderEngineState()));

  MarketOrderBookVector orderBooks;
  orderBooks.push_back(MakeOrderBook(t0, 100.0));                            // sets anchor at 100
  orderBooks.push_back(MakeOrderBook(t0 + std::chrono::seconds(2), 98.0));   // -2% => buy
  orderBooks.push_back(MakeOrderBook(t0 + std::chrono::seconds(4), 100.0));  // +~2% => sell

  engine.tradeRange(std::move(orderBooks), PublicTradeVector{});

  const auto closedOrders = engine.marketTraderEngineState().closedOrders();
  bool hasBuy = false;
  bool hasSell = false;
  for (const auto& order : closedOrders) {
    hasBuy |= order.side() == TradeSide::buy;
    hasSell |= order.side() == TradeSide::sell;
  }
  EXPECT_TRUE(hasBuy);
  EXPECT_TRUE(hasSell);
}

// Mean-reversion buys when the price is far below its recent moving average (strongly negative z-score).
TEST_F(MarketTraderSuiteTest, MeanReversionBuysOnStrongDip) {
  MarketTraderEngine engine(exchangeConfig, market, MonetaryAmount("0SOL"), MonetaryAmount("1000EUR"));
  // Use a short lookback so the 40-minute synthetic series below covers a full window.
  MeanReversionMarketTrader::Parameters params;
  params.lookback = std::chrono::minutes(30);
  params.entryZ = 1.5;
  engine.registerMarketTrader(
      std::make_unique<MeanReversionMarketTrader>("mean-reversion", engine.marketTraderEngineState(), params));

  MarketOrderBookVector orderBooks;
  // 20 stable points spread over 40 minutes (covers the 30-minute lookback), then a sharp drop.
  for (int i = 0; i < 20; ++i) {
    orderBooks.push_back(MakeOrderBook(t0 + std::chrono::minutes(2 * i), 100.0));
  }
  orderBooks.push_back(MakeOrderBook(t0 + std::chrono::minutes(40), 80.0));  // big dip => z << -1.5 => buy

  engine.tradeRange(std::move(orderBooks), PublicTradeVector{});

  EXPECT_GT(engine.marketTraderEngineState().availableBaseAmount(), MonetaryAmount("0SOL"));
}

// RSI buys when the market is strongly oversold (a sustained decline drives RSI toward 0).
TEST_F(MarketTraderSuiteTest, RsiBuysWhenOversold) {
  MarketTraderEngine engine(exchangeConfig, market, MonetaryAmount("0SOL"), MonetaryAmount("1000EUR"));
  RsiMarketTrader::Parameters params;
  params.rsiPeriods = 14;
  params.samplingPeriod = std::chrono::minutes(1);
  params.decisionInterval = std::chrono::minutes(1);
  params.priceStrategy = PriceStrategy::nibble;  // ensure an immediate fill for the assertion
  engine.registerMarketTrader(std::make_unique<RsiMarketTrader>("rsi", engine.marketTraderEngineState(), params));

  MarketOrderBookVector orderBooks;
  // 30 steadily declining points, one per minute -> only losses -> RSI ~ 0 -> oversold -> buy.
  for (int i = 0; i < 30; ++i) {
    orderBooks.push_back(MakeOrderBook(t0 + std::chrono::minutes(i), 130.0 - i));
  }

  engine.tradeRange(std::move(orderBooks), PublicTradeVector{});

  EXPECT_GT(engine.marketTraderEngineState().availableBaseAmount(), MonetaryAmount("0SOL"));
}

// A failed query returns an empty order book: no order can be placed on it, whatever the command.
TEST_F(MarketTraderSuiteTest, OrderBooksWithoutBothBidsAndAsksAreIgnored) {
  static constexpr std::array kPriceStrategies = {PriceStrategy::maker, PriceStrategy::nibble, PriceStrategy::taker};

  for (const TradeSide tradeSide : {TradeSide::buy, TradeSide::sell}) {
    for (const PriceStrategy priceStrategy : kPriceStrategies) {
      MarketTraderEngine engine(exchangeConfig, market, MonetaryAmount("10SOL"), MonetaryAmount("1000EUR"));
      const MarketTraderEngineState& state = engine.marketTraderEngineState();
      auto marketTrader =
          std::make_unique<ConstantCommandMarketTrader>(state, TraderCommand::Place(tradeSide, 100, priceStrategy));
      const ConstantCommandMarketTrader& trader = *marketTrader;
      engine.registerMarketTrader(std::move(marketTrader));

      TradeRangeStats stats = engine.tradeRange(makeUntradableOrderBooks(t0), PublicTradeVector{});

      EXPECT_EQ(stats.marketOrderBookStats.nbSuccessful, 0);
      EXPECT_EQ(stats.marketOrderBookStats.nbError, 3);
      EXPECT_EQ(trader.nbTurns, 0);
      EXPECT_TRUE(state.openedOrders().empty());
      EXPECT_TRUE(state.closedOrders().empty());
      EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("10SOL"));
      EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("1000EUR"));

      // Only the valid order book should be seen by the market trader
      MarketOrderBookVector orderBooks = makeUntradableOrderBooks(t0 + std::chrono::minutes(1));
      orderBooks.insert(orderBooks.begin() + 1, MakeOrderBook(t0 + std::chrono::minutes(1), 100.0));

      stats = engine.tradeRange(std::move(orderBooks), PublicTradeVector{});

      EXPECT_EQ(stats.marketOrderBookStats.nbSuccessful, 1);
      EXPECT_EQ(stats.marketOrderBookStats.nbError, 3);
      EXPECT_EQ(trader.nbTurns, 1);
      EXPECT_EQ(state.openedOrders().size() + state.closedOrders().size(), 1U);
      EXPECT_NO_THROW((void)engine.finalizeAndComputeResult());
    }
  }
}

// An opened order should survive to a failed query, and still be matched later on.
TEST_F(MarketTraderSuiteTest, OpenedOrderIsKeptAfterEmptyOrderBook) {
  MarketTraderEngine engine(exchangeConfig, market, MonetaryAmount("0SOL"), MonetaryAmount("1000EUR"));
  const MarketTraderEngineState& state = engine.marketTraderEngineState();
  engine.registerMarketTrader(
      std::make_unique<ConstantCommandMarketTrader>(state, TraderCommand::Place(TradeSide::buy)));

  const auto tradeOne = [&engine](MarketOrderBook marketOrderBook) {
    MarketOrderBookVector orderBooks;
    orderBooks.push_back(std::move(marketOrderBook));
    engine.tradeRange(std::move(orderBooks), PublicTradeVector{});
  };

  tradeOne(MakeOrderBook(t0, 100.0));  // maker buy at 99.5
  ASSERT_EQ(state.openedOrders().size(), 1U);

  tradeOne(MarketOrderBook(t0 + std::chrono::seconds(1), market, {}));
  EXPECT_EQ(state.openedOrders().size(), 1U);

  tradeOne(MakeOrderBook(t0 + std::chrono::seconds(2), 98.0));  // lowest ask at 98.5, our order is matched
  EXPECT_TRUE(state.openedOrders().empty());
  EXPECT_GT(state.availableBaseAmount(), MonetaryAmount("0SOL"));
}

// buy-and-hold should wait for an order book on which it can actually buy, and buy only once.
TEST_F(MarketTraderSuiteTest, BuyAndHoldBuysOnceAfterFailedQueries) {
  MarketTraderEngine engine(exchangeConfig, market, MonetaryAmount("0SOL"), MonetaryAmount("1000EUR"));
  const MarketTraderEngineState& state = engine.marketTraderEngineState();
  engine.registerMarketTrader(factory.construct("buy-and-hold", state));

  engine.tradeRange(makeUntradableOrderBooks(t0), PublicTradeVector{});
  EXPECT_TRUE(state.closedOrders().empty());

  MarketOrderBookVector orderBooks;
  orderBooks.push_back(MakeOrderBook(t0 + std::chrono::minutes(1), 100.0));
  orderBooks.push_back(MakeOrderBook(t0 + std::chrono::minutes(2), 101.0));
  engine.tradeRange(std::move(orderBooks), PublicTradeVector{});

  ASSERT_EQ(state.closedOrders().size(), 1U);
  EXPECT_EQ(state.closedOrders().front().side(), TradeSide::buy);
  EXPECT_GT(state.availableBaseAmount(), MonetaryAmount("0SOL"));
}

}  // namespace cct
