#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "abstract-market-trader.hpp"
#include "abstract-order-executor.hpp"
#include "cct_exception.hpp"
#include "cct_vector.hpp"
#include "exchange-config.hpp"
#include "exchange-name-enum.hpp"
#include "exchangeprivateapitypes.hpp"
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
#include "orderid.hpp"
#include "priceoptionsdef.hpp"
#include "public-trade-vector.hpp"
#include "rsi-trader.hpp"
#include "timedef.hpp"
#include "trade-range-stats.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"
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

// Gives the order books to the engine by successive calls to 'tradeRange' of at most 'nbOrderBooksPerCall' elements.
// Live auto trade mode gives them one by one, replay mode gives them by large chunks.
void TradeByChunks(MarketTraderEngine& engine, std::span<const MarketOrderBook> orderBooks,
                   std::size_t nbOrderBooksPerCall) {
  while (!orderBooks.empty()) {
    const auto chunk = orderBooks.first(std::min(nbOrderBooksPerCall, orderBooks.size()));
    engine.tradeRange(MarketOrderBookVector(chunk.begin(), chunk.end()), PublicTradeVector{});
    orderBooks = orderBooks.subspan(chunk.size());
  }
}

// Algorithms that need several order books to take a decision.
constexpr std::string_view kHistoryBasedAlgorithms[] = {"mean-reversion",
                                                        "mean-reversion-conservative",
                                                        "mean-reversion-aggressive",
                                                        "ma-crossover",
                                                        "trend-slow",
                                                        "trend-medium",
                                                        "rsi",
                                                        "rsi-fast",
                                                        "bollinger"};

class MarketTraderAllAlgorithmsTest : public MarketTraderSuiteTest,
                                      public ::testing::WithParamInterface<std::string_view> {
 protected:
  struct TradingOutcome {
    OpenedOrderVector openedOrders;
    ClosedOrderVector closedOrders;
    MonetaryAmount quoteAmountDelta;
  };

  TradingOutcome computeOutcome(std::string_view algorithmName, std::span<const MarketOrderBook> orderBooks,
                                std::size_t nbOrderBooksPerCall) const {
    MarketTraderEngine engine(exchangeConfig, market, MonetaryAmount("10SOL"), MonetaryAmount("10000EUR"));
    const MarketTraderEngineState& state = engine.marketTraderEngineState();
    engine.registerMarketTrader(factory.construct(algorithmName, state));

    TradeByChunks(engine, orderBooks, nbOrderBooksPerCall);

    TradingOutcome outcome;
    outcome.openedOrders.assign(state.openedOrders().begin(), state.openedOrders().end());
    outcome.closedOrders.assign(state.closedOrders().begin(), state.closedOrders().end());
    outcome.quoteAmountDelta = engine.finalizeAndComputeResult().quoteAmountDelta();
    return outcome;
  }

  // Two periods of 4 days of order books (so that the longest history of 48 hours is covered), one every 5 minutes,
  // separated by a hole of 3 days (longer than the longest history).
  // Slow oscillation for the trend algorithms, with regular short spikes for the mean reversion ones.
  MarketOrderBookVector makeOscillatingOrderBooks() const {
    static constexpr int kSpikePeriod = 101;

    MarketOrderBookVector orderBooks;
    for (const TimePoint periodStartTime : {t0, secondPeriodStartTime}) {
      for (int pos = 0; pos < 4 * 24 * 12; ++pos) {
        double mid = 1000.0 + (100.0 * std::sin(2 * std::numbers::pi * pos / (36 * 12)));
        if (pos % kSpikePeriod == kSpikePeriod - 1) {
          mid += (pos / kSpikePeriod) % 2 == 0 ? -200.0 : 200.0;
        }
        orderBooks.push_back(MakeOrderBook(periodStartTime + std::chrono::minutes(5 * pos), mid));
      }
    }
    return orderBooks;
  }

  TimePoint secondPeriodStartTime{t0 + std::chrono::days(7)};
};

class MarketTraderHistoryBasedAlgorithmsTest : public MarketTraderAllAlgorithmsTest {};

std::string AlgorithmTestName(const ::testing::TestParamInfo<std::string_view>& info) {
  std::string name(info.param);
  std::ranges::replace(name, '-', '_');
  return name;
}

// Market trader that records the history it is given at last turn, without any trade.
class HistoryRecorderMarketTrader : public AbstractMarketTrader {
 public:
  HistoryRecorderMarketTrader(const MarketTraderEngineState& marketTraderEngineState, Duration historyDuration)
      : AbstractMarketTrader("history-recorder", marketTraderEngineState), _historyDuration(historyDuration) {}

  TraderCommand trade(const MarketDataView& marketDataView) override {
    const auto orderBooks = marketDataView.pastMarketOrderBooks();
    lastHistory.assign(orderBooks.begin(), orderBooks.end());
    return TraderCommand::Wait();
  }

  [[nodiscard]] Duration historyDuration() const override { return _historyDuration; }

  MarketOrderBookVector lastHistory;

 private:
  Duration _historyDuration;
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

// Start amounts in other currencies than the ones of the market would make all trades fail later on.
TEST_F(MarketTraderSuiteTest, StartAmountsShouldBeInMarketCurrencies) {
  const auto createEngine = [this](MonetaryAmount startAmountBase, MonetaryAmount startAmountQuote) {
    return MarketTraderEngine(exchangeConfig, market, startAmountBase, startAmountQuote);
  };

  EXPECT_NO_THROW(createEngine(MonetaryAmount("10SOL"), MonetaryAmount("1000EUR")));

  EXPECT_THROW(createEngine(MonetaryAmount("10BTC"), MonetaryAmount("1000EUR")), exception);
  EXPECT_THROW(createEngine(MonetaryAmount("10SOL"), MonetaryAmount("1000USD")), exception);
  EXPECT_THROW(createEngine(MonetaryAmount("10SOL"), MonetaryAmount(50, "%EUR")), exception);
  EXPECT_THROW(createEngine(MonetaryAmount("1000EUR"), MonetaryAmount("10SOL")), exception);
  EXPECT_THROW(createEngine(MonetaryAmount{}, MonetaryAmount{}), exception);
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

class MarketTraderRejectedOrdersTest : public MarketTraderSuiteTest {
 protected:
  // Order executor that rejects the first orders, and then immediately matches the other ones at their price.
  class RejectingOrderExecutor : public AbstractOrderExecutor {
   public:
    RejectingOrderExecutor(int nbRejections, vector<TradeSide>& placedSides)
        : _placedSides(placedSides), _nbRejections(nbRejections) {}

    [[nodiscard]] MonetaryAmount availableBaseAmount() const override { return _base; }
    [[nodiscard]] MonetaryAmount availableQuoteAmount() const override { return _quote; }

    api::OrderInfo placeOrder([[maybe_unused]] OrderIdView orderId, TradeSide tradeSide, MonetaryAmount from,
                              MonetaryAmount price, [[maybe_unused]] PriceStrategy priceStrategy) override {
      _placedSides.push_back(tradeSide);

      const bool isSell = tradeSide == TradeSide::sell;
      if (static_cast<int>(_placedSides.size()) <= _nbRejections) {
        return {isSell ? TradedAmounts("SOL", "EUR") : TradedAmounts("EUR", "SOL"), true};
      }

      const MonetaryAmount to = isSell ? from.toNeutral() * price : MonetaryAmount(from / price, "SOL");
      (isSell ? _base : _quote) -= from;
      (isSell ? _quote : _base) += to;
      return {TradedAmounts(from, to), true};
    }

    api::OrderInfo queryOrder([[maybe_unused]] OrderIdView orderId) override { return {}; }
    api::OrderInfo cancelOrder([[maybe_unused]] OrderIdView orderId) override { return {}; }

   private:
    MonetaryAmount _base{"10SOL"};
    MonetaryAmount _quote{"1000EUR"};
    vector<TradeSide>& _placedSides;
    int _nbRejections;
  };

  // One order book per minute with given prices. The first 'nbRejections' orders are rejected.
  template <class MarketTraderT>
  vector<TradeSide> computePlacedSides(const typename MarketTraderT::Parameters& parameters,
                                       std::span<const double> prices, int nbRejections) {
    vector<TradeSide> placedSides;

    MarketTraderEngine engine(exchangeConfig, market, MonetaryAmount("10SOL"), MonetaryAmount("1000EUR"));
    engine.registerMarketTrader(
        std::make_unique<MarketTraderT>(MarketTraderT::kName, engine.marketTraderEngineState(), parameters));
    engine.startLiveMode(ExchangeNameEnum::kraken, ProfitAndLossBounds{},
                         std::make_unique<RejectingOrderExecutor>(nbRejections, placedSides));

    MarketOrderBookVector orderBooks;
    TimePoint time = t0;
    for (const double price : prices) {
      orderBooks.push_back(MakeOrderBook(time, price));
      time += std::chrono::minutes(1);
    }
    TradeByChunks(engine, orderBooks, 1);
    return placedSides;
  }
};

// The position of the algorithm should not change if its order is rejected: the buy should be tried again as long as
// the price is low, and only once when it is accepted.
TEST_F(MarketTraderRejectedOrdersTest, MeanReversionRetriesRejectedOrders) {
  MeanReversionMarketTrader::Parameters params;
  params.lookback = std::chrono::minutes(30);
  params.entryZ = 1.5;

  vector<double> prices(31, 100.0);
  prices.insert(prices.end(), 3, 80.0);

  const auto computeSides = [&](int nbRejections) {
    return computePlacedSides<MeanReversionMarketTrader>(params, prices, nbRejections);
  };

  EXPECT_EQ(computeSides(0), vector<TradeSide>(1U, TradeSide::buy));
  EXPECT_EQ(computeSides(2), vector<TradeSide>(3U, TradeSide::buy));
}

TEST_F(MarketTraderRejectedOrdersTest, RsiRetriesRejectedOrders) {
  RsiMarketTrader::Parameters params;
  params.samplingPeriod = std::chrono::minutes(1);
  params.decisionInterval = std::chrono::minutes(1);

  // Oversold, and then overbought
  vector<double> prices;
  for (int pos = 0; pos < 30; ++pos) {
    prices.push_back(130.0 - pos);
  }
  for (int pos = 0; pos < 30; ++pos) {
    prices.push_back(101.0 + pos);
  }

  const auto computeSides = [&](int nbRejections) {
    return computePlacedSides<RsiMarketTrader>(params, prices, nbRejections);
  };

  EXPECT_EQ(computeSides(0), (vector<TradeSide>{TradeSide::buy, TradeSide::sell}));
  EXPECT_EQ(computeSides(2), (vector<TradeSide>{TradeSide::buy, TradeSide::buy, TradeSide::buy, TradeSide::sell}));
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

// Live auto trade mode provides a single order book per turn: decisions should be the same as in replay mode.
TEST_P(MarketTraderAllAlgorithmsTest, DecisionsDoNotDependOnNbOrderBooksPerCall) {
  const std::string_view algorithmName = GetParam();
  const MarketOrderBookVector orderBooks = makeOscillatingOrderBooks();
  const TradingOutcome expectedOutcome = computeOutcome(algorithmName, orderBooks, orderBooks.size());

  if (std::ranges::contains(kHistoryBasedAlgorithms, algorithmName)) {
    // Otherwise the checks below would be meaningless
    ASSERT_FALSE(expectedOutcome.openedOrders.empty() && expectedOutcome.closedOrders.empty());
  }

  for (const std::size_t nbOrderBooksPerCall : {1, 7, 500}) {
    const TradingOutcome outcome = computeOutcome(algorithmName, orderBooks, nbOrderBooksPerCall);

    EXPECT_TRUE(std::ranges::equal(outcome.openedOrders, expectedOutcome.openedOrders)) << nbOrderBooksPerCall;
    EXPECT_TRUE(std::ranges::equal(outcome.closedOrders, expectedOutcome.closedOrders)) << nbOrderBooksPerCall;
    EXPECT_EQ(outcome.quoteAmountDelta, expectedOutcome.quoteAmountDelta) << nbOrderBooksPerCall;
  }
}

INSTANTIATE_TEST_SUITE_P(AllAlgorithms, MarketTraderAllAlgorithmsTest,
                         ::testing::ValuesIn(MarketTraderFactory().allSupportedAlgorithms()), AlgorithmTestName);

// After a hole in the data, algorithms should wait for their history to be complete again instead of trading with a few
// order books only.
TEST_P(MarketTraderHistoryBasedAlgorithmsTest, NoOrderPlacedWithIncompleteHistory) {
  const std::string_view algorithmName = GetParam();
  const MarketTraderEngineState state(MonetaryAmount("10SOL"), MonetaryAmount("10000EUR"));
  const Duration historyDuration = factory.construct(algorithmName, state)->historyDuration();
  const MarketOrderBookVector orderBooks = makeOscillatingOrderBooks();

  for (const std::size_t nbOrderBooksPerCall : {std::size_t{1}, std::size_t{orderBooks.size()}}) {
    const TradingOutcome outcome = computeOutcome(algorithmName, orderBooks, nbOrderBooksPerCall);
    const auto isPlacedWithIncompleteHistory = [this, historyDuration](const auto& order) {
      return order.placedTime() < t0 + historyDuration ||
             (order.placedTime() >= secondPeriodStartTime &&
              order.placedTime() < secondPeriodStartTime + historyDuration);
    };

    EXPECT_TRUE(std::ranges::none_of(outcome.openedOrders, isPlacedWithIncompleteHistory)) << nbOrderBooksPerCall;
    EXPECT_TRUE(std::ranges::none_of(outcome.closedOrders, isPlacedWithIncompleteHistory)) << nbOrderBooksPerCall;
  }
}

INSTANTIATE_TEST_SUITE_P(HistoryBasedAlgorithms, MarketTraderHistoryBasedAlgorithmsTest,
                         ::testing::ValuesIn(kHistoryBasedAlgorithms), AlgorithmTestName);

TEST_F(MarketTraderSuiteTest, HistoryIsLimitedToRequestedDurationAndRestartsAfterHole) {
  static constexpr int kHistoryDurationInMinutes = 10;

  MarketTraderEngine engine(exchangeConfig, market, MonetaryAmount("0SOL"), MonetaryAmount("1000EUR"));
  auto marketTrader = std::make_unique<HistoryRecorderMarketTrader>(engine.marketTraderEngineState(),
                                                                    std::chrono::minutes(kHistoryDurationInMinutes));
  const HistoryRecorderMarketTrader& recorder = *marketTrader;
  engine.registerMarketTrader(std::move(marketTrader));

  for (const TimePoint periodStartTime : {t0, t0 + std::chrono::hours(5)}) {
    MarketOrderBookVector expectedHistory;
    for (int minute = 0; minute < 100; ++minute) {
      expectedHistory.push_back(MakeOrderBook(periodStartTime + std::chrono::minutes(minute), 100.0 + minute));
      if (minute > kHistoryDurationInMinutes) {
        expectedHistory.erase(expectedHistory.begin());
      }

      TradeByChunks(engine, std::span(expectedHistory).last(1), 1);

      ASSERT_EQ(recorder.lastHistory, expectedHistory) << minute;
    }
  }
}

}  // namespace cct
