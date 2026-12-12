#include "market-trader-engine.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include "abstract-market-trader.hpp"
#include "abstract-order-executor.hpp"
#include "cct_vector.hpp"
#include "closed-order.hpp"
#include "exchange-config.hpp"
#include "exchange-name-enum.hpp"
#include "market-data-view.hpp"
#include "market-order-book-vector.hpp"
#include "market-trader-engine-state.hpp"
#include "market-trading-result.hpp"
#include "market.hpp"
#include "marketorderbook.hpp"
#include "monetaryamount.hpp"
#include "opened-order.hpp"
#include "order-book-line.hpp"
#include "orderid.hpp"
#include "priceoptionsdef.hpp"
#include "public-trade-vector.hpp"
#include "timedef.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"
#include "trader-command.hpp"
#include "tradeside.hpp"

namespace cct {

namespace {
constexpr Market kMarket{"SOL", "EUR"};
constexpr MonetaryAmount kLargeVolume{1000, "SOL"};

// Market trader that returns the given commands one by one, and then waits.
class ScriptedMarketTrader : public AbstractMarketTrader {
 public:
  ScriptedMarketTrader(const MarketTraderEngineState& marketTraderEngineState, vector<TraderCommand> commands)
      : AbstractMarketTrader("scripted", marketTraderEngineState), _commands(std::move(commands)) {}

  TraderCommand trade([[maybe_unused]] const MarketDataView& marketDataView) override {
    return nbTurns < _commands.size() ? _commands[nbTurns++] : (++nbTurns, TraderCommand::Wait());
  }

  vector<TraderCommand>::size_type nbTurns{};

 private:
  vector<TraderCommand> _commands;
};

// Order executor whose answers are set by the test.
class FakeOrderExecutor : public AbstractOrderExecutor {
 public:
  struct PlacedOrder {
    OrderId id;
    MonetaryAmount from;
    MonetaryAmount price;
    TradeSide side;
    PriceStrategy priceStrategy;
  };

  [[nodiscard]] MonetaryAmount availableBaseAmount() const override { return base; }
  [[nodiscard]] MonetaryAmount availableQuoteAmount() const override { return quote; }

  api::OrderInfo placeOrder(OrderIdView orderId, TradeSide tradeSide, MonetaryAmount from, MonetaryAmount price,
                            PriceStrategy priceStrategy) override {
    placedOrders.emplace_back(OrderId(orderId), from, price, tradeSide, priceStrategy);
    return placedInfo;
  }

  api::OrderInfo queryOrder([[maybe_unused]] OrderIdView orderId) override {
    ++nbQueries;
    return queriedInfo;
  }

  api::OrderInfo cancelOrder([[maybe_unused]] OrderIdView orderId) override {
    ++nbCancels;
    return cancelledInfo;
  }

  vector<PlacedOrder> placedOrders;
  api::OrderInfo placedInfo;
  api::OrderInfo queriedInfo;
  api::OrderInfo cancelledInfo;
  MonetaryAmount base;
  MonetaryAmount quote;
  int nbQueries{};
  int nbCancels{};
};

api::OrderInfo MakeOrderInfo(std::string_view tradedFrom, std::string_view tradedTo, bool isClosed) {
  return {TradedAmounts(MonetaryAmount(tradedFrom), MonetaryAmount(tradedTo)), isClosed};
}

}  // namespace

class MarketTraderEngineTest : public ::testing::Test {
 protected:
  void registerScript(MarketTraderEngine& engine, vector<TraderCommand> commands) {
    auto marketTrader = std::make_unique<ScriptedMarketTrader>(engine.marketTraderEngineState(), std::move(commands));
    pMarketTrader = marketTrader.get();
    engine.registerMarketTrader(std::move(marketTrader));
  }

  // Executes one turn with an order book with a single line on each side
  void trade(MarketTraderEngine& engine, std::string_view bidPrice, std::string_view askPrice,
             MonetaryAmount volume = kLargeVolume) {
    time += std::chrono::minutes(1);

    MarketOrderBookLines lines;
    lines.pushBid(volume, MonetaryAmount(bidPrice, kMarket.quote()));
    lines.pushAsk(volume, MonetaryAmount(askPrice, kMarket.quote()));

    MarketOrderBookVector orderBooks;
    orderBooks.emplace_back(time, kMarket, lines);
    engine.tradeRange(std::move(orderBooks), PublicTradeVector{});
  }

  schema::ExchangeConfig exchangeConfig;  // default config => zero trade fees
  TimePoint time{Clock::now()};
  ScriptedMarketTrader* pMarketTrader{};
};

class MarketTraderEngineSimulatedOrdersTest : public MarketTraderEngineTest {
 protected:
  MarketTraderEngine engine{exchangeConfig, kMarket, MonetaryAmount("10SOL"), MonetaryAmount("1000EUR")};
  const MarketTraderEngineState& state{engine.marketTraderEngineState()};
};

// No gain nor loss should come from the difference between the price of the order and the one of the new order book
TEST_F(MarketTraderEngineSimulatedOrdersTest, OpenedBuyOrderIsMatchedAtItsOwnPrice) {
  registerScript(engine, {TraderCommand::Place(TradeSide::buy, 100, PriceStrategy::maker)});

  trade(engine, "100", "101");
  trade(engine, "89", "90");

  ASSERT_EQ(state.closedOrders().size(), 1U);
  EXPECT_EQ(state.closedOrders().front().price(), MonetaryAmount("100EUR"));
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("20SOL"));
  EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("0EUR"));
}

TEST_F(MarketTraderEngineSimulatedOrdersTest, OpenedSellOrderIsMatchedAtItsOwnPrice) {
  registerScript(engine, {TraderCommand::Place(TradeSide::sell, 100, PriceStrategy::maker)});

  trade(engine, "100", "101");
  trade(engine, "111", "112");

  ASSERT_EQ(state.closedOrders().size(), 1U);
  EXPECT_EQ(state.closedOrders().front().price(), MonetaryAmount("101EUR"));
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("0SOL"));
  EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("2010EUR"));
}

TEST_F(MarketTraderEngineSimulatedOrdersTest, ImmediatelyMatchedPartIsKeptAfterCancel) {
  registerScript(engine,
                 {TraderCommand::Place(TradeSide::sell, 100, PriceStrategy::nibble), TraderCommand::Cancel("1")});

  trade(engine, "100", "101", MonetaryAmount("4SOL"));
  ASSERT_EQ(state.openedOrders().size(), 1U);
  EXPECT_EQ(state.openedOrders().front().matchedVolume(), MonetaryAmount("4SOL"));
  EXPECT_EQ(state.openedOrders().front().remainingVolume(), MonetaryAmount("6SOL"));

  trade(engine, "98", "99");

  EXPECT_TRUE(state.openedOrders().empty());
  ASSERT_EQ(state.closedOrders().size(), 1U);
  EXPECT_EQ(state.closedOrders().front().id(), "1");
  EXPECT_EQ(state.closedOrders().front().matchedVolume(), MonetaryAmount("4SOL"));
  EXPECT_EQ(state.closedOrders().front().price(), MonetaryAmount("100EUR"));
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("6SOL"));
  EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("1400EUR"));
}

TEST_F(MarketTraderEngineSimulatedOrdersTest, AllMatchedPartsAreInASingleClosedOrder) {
  registerScript(engine, {TraderCommand::Place(TradeSide::buy, 100, PriceStrategy::nibble)});

  trade(engine, "99", "100", MonetaryAmount("3SOL"));
  ASSERT_EQ(state.openedOrders().size(), 1U);
  trade(engine, "99", "100", MonetaryAmount("2SOL"));
  ASSERT_EQ(state.openedOrders().size(), 1U);
  trade(engine, "99", "100");

  EXPECT_TRUE(state.openedOrders().empty());
  ASSERT_EQ(state.closedOrders().size(), 1U);
  EXPECT_EQ(state.closedOrders().front().matchedVolume(), MonetaryAmount("10SOL"));
  EXPECT_EQ(state.closedOrders().front().price(), MonetaryAmount("100EUR"));
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("20SOL"));
  EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("0EUR"));
}

// Market traders should see each trade once as a new one, and never the ones that are more recent than the order book
TEST_F(MarketTraderEngineSimulatedOrdersTest, PublicTradesFollowTheOrderBooks) {
  struct NbTrades {
    bool operator==(const NbTrades&) const noexcept = default;

    std::size_t current;
    std::size_t past;
  };

  class TradesRecorderMarketTrader : public AbstractMarketTrader {
   public:
    TradesRecorderMarketTrader(const MarketTraderEngineState& marketTraderEngineState, vector<NbTrades>& nbTrades)
        : AbstractMarketTrader("trades-recorder", marketTraderEngineState), _nbTrades(nbTrades) {}

    TraderCommand trade(const MarketDataView& marketDataView) override {
      _nbTrades.emplace_back(marketDataView.currentPublicTrades().size(), marketDataView.pastPublicTrades().size());
      return TraderCommand::Wait();
    }

   private:
    vector<NbTrades>& _nbTrades;
  };

  vector<NbTrades> nbTrades;
  engine.registerMarketTrader(std::make_unique<TradesRecorderMarketTrader>(state, nbTrades));

  MarketOrderBookLines lines;
  lines.pushBid(kLargeVolume, MonetaryAmount("99EUR"));
  lines.pushAsk(kLargeVolume, MonetaryAmount("100EUR"));

  MarketOrderBookVector orderBooks;
  for (const int minutes : {0, 10, 20, 30}) {
    orderBooks.emplace_back(time + std::chrono::minutes(minutes), kMarket, lines);
  }
  PublicTradeVector trades;
  for (const int minutes : {5, 6, 25, 35}) {
    trades.emplace_back(TradeSide::buy, MonetaryAmount("1SOL"), MonetaryAmount("100EUR"),
                        time + std::chrono::minutes(minutes));
  }
  engine.tradeRange(std::move(orderBooks), std::move(trades));

  EXPECT_EQ(nbTrades, (vector<NbTrades>{{0, 0}, {2, 2}, {0, 2}, {1, 3}}));
}

class MarketTraderEngineStopTest : public MarketTraderEngineTest {
 protected:
  // With a first bid price of 99 EUR, start amounts are worth 1990 EUR
  MarketTraderEngine engine{exchangeConfig, kMarket, MonetaryAmount("10SOL"), MonetaryAmount("1000EUR")};
  const MarketTraderEngineState& state{engine.marketTraderEngineState()};
};

TEST_F(MarketTraderEngineStopTest, ProtectLossSellsOnlyTheBoughtAmount) {
  registerScript(engine, {TraderCommand::Place(TradeSide::buy, 100, PriceStrategy::taker)});
  engine.startLiveMode(ExchangeNameEnum::kraken, ProfitAndLossBounds{.minPercentage = -10});

  trade(engine, "99", "100");
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("20SOL"));

  // Profit and loss is -150 EUR, more than -10 % of 1990 EUR
  trade(engine, "85", "86");
  EXPECT_FALSE(engine.isStopped());
  EXPECT_EQ(pMarketTrader->nbTurns, 2U);

  // -200 EUR
  trade(engine, "80", "81");
  EXPECT_TRUE(engine.isStopped());
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("10SOL"));
  EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("800EUR"));

  // The market trader is not called anymore
  trade(engine, "150", "151");
  EXPECT_EQ(pMarketTrader->nbTurns, 2U);

  const MarketTradingResult result = engine.finalizeAndComputeResult();
  EXPECT_EQ(result.quoteAmountDelta(), MonetaryAmount("-200EUR"));
  EXPECT_EQ(result.matchedOrders().size(), 2U);
}

TEST_F(MarketTraderEngineStopTest, SecureProfit) {
  registerScript(engine, {TraderCommand::Place(TradeSide::buy, 100, PriceStrategy::taker)});
  engine.startLiveMode(ExchangeNameEnum::kraken, ProfitAndLossBounds{.maxPercentage = 10});

  trade(engine, "99", "100");
  // A loss should not stop the engine as only the profit is bounded
  trade(engine, "1", "2");
  trade(engine, "119", "120");
  EXPECT_FALSE(engine.isStopped());

  trade(engine, "120", "121");
  EXPECT_TRUE(engine.isStopped());
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("10SOL"));
  EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("1200EUR"));
}

TEST_F(MarketTraderEngineStopTest, NeverStopsWithoutBounds) {
  registerScript(engine, {TraderCommand::Place(TradeSide::buy, 100, PriceStrategy::taker)});
  engine.startLiveMode(ExchangeNameEnum::kraken, ProfitAndLossBounds{});

  trade(engine, "99", "100");
  trade(engine, "0.01", "0.02");
  trade(engine, "100000", "100001");

  EXPECT_FALSE(engine.isStopped());
  EXPECT_EQ(pMarketTrader->nbTurns, 3U);
}

TEST_F(MarketTraderEngineStopTest, PositionIsClosedInSeveralTurnsIfOrderBookIsTooSmall) {
  registerScript(engine, {TraderCommand::Place(TradeSide::buy, 50, PriceStrategy::taker),
                          TraderCommand::Place(TradeSide::buy, 100, PriceStrategy::maker)});
  engine.startLiveMode(ExchangeNameEnum::kraken, ProfitAndLossBounds{.minPercentage = -5});

  trade(engine, "99", "100");  // 5 SOL bought
  trade(engine, "90", "91");   // 500 EUR are reserved by the opened buy order @ 90 EUR
  ASSERT_EQ(state.openedOrders().size(), 1U);
  ASSERT_EQ(state.availableQuoteAmount(), MonetaryAmount("0EUR"));

  // The maker order is fully matched, and the loss is now larger than 5 %. 10.55555555 SOL are to be sold.
  trade(engine, "70", "71", MonetaryAmount("8SOL"));
  EXPECT_FALSE(engine.isStopped());
  EXPECT_TRUE(state.openedOrders().empty());
  EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("560EUR"));

  trade(engine, "60", "61", MonetaryAmount("8SOL"));
  EXPECT_TRUE(engine.isStopped());
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("10SOL"));
}

TEST_F(MarketTraderEngineStopTest, OpenedOrdersAreCancelled) {
  registerScript(engine, {TraderCommand::Place(TradeSide::buy, 50, PriceStrategy::taker),
                          TraderCommand::Place(TradeSide::sell, 100, PriceStrategy::maker)});
  engine.startLiveMode(ExchangeNameEnum::kraken, ProfitAndLossBounds{.minPercentage = -5});

  trade(engine, "99", "100");  // 5 SOL bought
  trade(engine, "99", "100");  // 15 SOL are reserved by the opened sell order
  ASSERT_EQ(state.openedOrders().size(), 1U);
  ASSERT_EQ(state.availableBaseAmount(), MonetaryAmount("0SOL"));

  trade(engine, "70", "71");
  EXPECT_TRUE(engine.isStopped());
  EXPECT_TRUE(state.openedOrders().empty());
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("10SOL"));
  EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("850EUR"));
}

// Loss is caused by the increase of the price after a sell of the start amount, buying it back is not what is expected.
TEST_F(MarketTraderEngineStopTest, SoldStartAmountIsNotBoughtBack) {
  registerScript(engine, {TraderCommand::Place(TradeSide::sell, 100, PriceStrategy::taker)});
  engine.startLiveMode(ExchangeNameEnum::kraken, ProfitAndLossBounds{.minPercentage = -10});

  trade(engine, "99", "100");
  EXPECT_FALSE(engine.isStopped());
  trade(engine, "120", "121");

  EXPECT_TRUE(engine.isStopped());
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("0SOL"));
  EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("1990EUR"));
}

class MarketTraderEngineExecutorTest : public MarketTraderEngineTest {
 protected:
  void start(vector<TraderCommand> commands, ProfitAndLossBounds profitAndLossBounds = {}) {
    registerScript(engine, std::move(commands));
    auto orderExecutor = std::make_unique<FakeOrderExecutor>();
    pExecutor = orderExecutor.get();
    pExecutor->base = MonetaryAmount("10SOL");
    pExecutor->quote = MonetaryAmount("1000EUR");
    engine.startLiveMode(ExchangeNameEnum::kraken, profitAndLossBounds, std::move(orderExecutor));
  }

  MarketTraderEngine engine{exchangeConfig, kMarket, MonetaryAmount("10SOL"), MonetaryAmount("1000EUR")};
  const MarketTraderEngineState& state{engine.marketTraderEngineState()};
  FakeOrderExecutor* pExecutor{};
};

TEST_F(MarketTraderEngineExecutorTest, OrderIsMatchedInSeveralTurns) {
  start({TraderCommand::Place(TradeSide::buy, 50)});

  pExecutor->placedInfo = MakeOrderInfo("0EUR", "0SOL", false);
  pExecutor->quote = MonetaryAmount("500EUR");
  trade(engine, "100", "101");

  ASSERT_EQ(pExecutor->placedOrders.size(), 1U);
  const FakeOrderExecutor::PlacedOrder& placedOrder = pExecutor->placedOrders.front();
  EXPECT_EQ(placedOrder.from, MonetaryAmount("500EUR"));
  EXPECT_EQ(placedOrder.price, MonetaryAmount("100EUR"));
  EXPECT_EQ(placedOrder.side, TradeSide::buy);
  EXPECT_EQ(placedOrder.priceStrategy, PriceStrategy::maker);

  ASSERT_EQ(state.openedOrders().size(), 1U);
  EXPECT_EQ(state.openedOrders().front().id(), placedOrder.id);
  EXPECT_EQ(state.openedOrders().front().remainingVolume(), MonetaryAmount("5SOL"));
  EXPECT_TRUE(state.closedOrders().empty());
  EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("500EUR"));

  // The order book would match a simulated order, but only the order executor knows the real status
  pExecutor->queriedInfo = MakeOrderInfo("200EUR", "2SOL", false);
  pExecutor->base = MonetaryAmount("12SOL");
  trade(engine, "90", "91");

  ASSERT_EQ(state.openedOrders().size(), 1U);
  EXPECT_EQ(state.openedOrders().front().matchedVolume(), MonetaryAmount("2SOL"));
  EXPECT_EQ(state.openedOrders().front().remainingVolume(), MonetaryAmount("3SOL"));
  ASSERT_EQ(state.closedOrders().size(), 1U);
  EXPECT_EQ(state.closedOrders().front().matchedVolume(), MonetaryAmount("2SOL"));
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("12SOL"));

  // Traded amounts are cumulative
  pExecutor->queriedInfo = MakeOrderInfo("480EUR", "5SOL", true);
  pExecutor->base = MonetaryAmount("15SOL");
  pExecutor->quote = MonetaryAmount("520EUR");
  trade(engine, "90", "91");

  EXPECT_TRUE(state.openedOrders().empty());
  ASSERT_EQ(state.closedOrders().size(), 1U);
  EXPECT_EQ(state.closedOrders().front().matchedVolume(), MonetaryAmount("5SOL"));
  EXPECT_EQ(state.closedOrders().front().price(), MonetaryAmount("96EUR"));
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("15SOL"));
  EXPECT_EQ(state.availableQuoteAmount(), MonetaryAmount("520EUR"));

  // Closed order is not queried anymore
  trade(engine, "90", "91");
  EXPECT_EQ(pExecutor->nbQueries, 2);

  // -480 + 5 * 90
  EXPECT_EQ(engine.finalizeAndComputeResult().quoteAmountDelta(), MonetaryAmount("-30EUR"));
  EXPECT_EQ(pExecutor->nbCancels, 0);
}

TEST_F(MarketTraderEngineExecutorTest, RejectedOrderIsIgnored) {
  start({TraderCommand::Place(TradeSide::sell, 100)});

  pExecutor->placedInfo = MakeOrderInfo("0SOL", "0EUR", true);
  trade(engine, "100", "101");

  EXPECT_EQ(pExecutor->placedOrders.size(), 1U);
  EXPECT_TRUE(state.openedOrders().empty());
  EXPECT_TRUE(state.closedOrders().empty());
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("10SOL"));
}

TEST_F(MarketTraderEngineExecutorTest, UpdatePriceReplacesOnlyTheUnmatchedVolume) {
  start({TraderCommand::Place(TradeSide::sell, 100), TraderCommand::UpdatePrice("1")});

  pExecutor->placedInfo = MakeOrderInfo("0SOL", "0EUR", false);
  trade(engine, "100", "101");

  // A part of the order is matched just before its cancel
  pExecutor->queriedInfo = MakeOrderInfo("1SOL", "101EUR", false);
  pExecutor->cancelledInfo = MakeOrderInfo("4SOL", "404EUR", true);
  trade(engine, "98", "99");

  ASSERT_EQ(pExecutor->placedOrders.size(), 2U);
  EXPECT_EQ(pExecutor->placedOrders.back().from, MonetaryAmount("6SOL"));
  EXPECT_EQ(pExecutor->placedOrders.back().price, MonetaryAmount("99EUR"));
  EXPECT_NE(pExecutor->placedOrders.back().id, pExecutor->placedOrders.front().id);

  ASSERT_EQ(state.openedOrders().size(), 1U);
  EXPECT_EQ(state.openedOrders().front().originalVolume(), MonetaryAmount("6SOL"));
  ASSERT_EQ(state.closedOrders().size(), 1U);
  EXPECT_EQ(state.closedOrders().front().matchedVolume(), MonetaryAmount("4SOL"));
}

class MarketTraderEngineUpdateBuyPriceTest : public MarketTraderEngineExecutorTest {
 protected:
  // Places a buy order of 10 SOL @ 100 EUR, then updates its price. Its cancel returns the given traded amounts.
  void updatePrice(std::string_view tradedFrom, std::string_view tradedTo) {
    start({TraderCommand::Place(TradeSide::buy, 100), TraderCommand::UpdatePrice("1")});

    pExecutor->placedInfo = MakeOrderInfo("0EUR", "0SOL", false);
    pExecutor->queriedInfo = pExecutor->placedInfo;
    pExecutor->cancelledInfo = MakeOrderInfo(tradedFrom, tradedTo, true);
    trade(engine, "100", "101");
    ASSERT_EQ(pExecutor->placedOrders.size(), 1U);
    ASSERT_EQ(pExecutor->placedOrders.front().from, MonetaryAmount("1000EUR"));

    // Quote amount is still available after the cancel, whatever the traded amounts
    trade(engine, "102", "103");
    EXPECT_EQ(pExecutor->nbCancels, 1);
  }
};

// The fees should not be mistaken for an unmatched part
TEST_F(MarketTraderEngineUpdateBuyPriceTest, NoNewOrderIfFullyMatchedWithFeeInBase) {
  updatePrice("1000EUR", "9.975SOL");
  EXPECT_EQ(pExecutor->placedOrders.size(), 1U);
}

TEST_F(MarketTraderEngineUpdateBuyPriceTest, NoNewOrderIfFullyMatchedWithFeeInQuote) {
  updatePrice("1002.5EUR", "10SOL");
  EXPECT_EQ(pExecutor->placedOrders.size(), 1U);
}

TEST_F(MarketTraderEngineUpdateBuyPriceTest, NoNewOrderIfFullyMatchedAtBetterPrice) {
  exchangeConfig.tradeFees.taker = MonetaryAmount("0.25");
  updatePrice("990EUR", "9.975SOL");
  EXPECT_EQ(pExecutor->placedOrders.size(), 1U);
}

TEST_F(MarketTraderEngineUpdateBuyPriceTest, OnlyTheUnspentAmountIsPlacedAgain) {
  updatePrice("400EUR", "3.99SOL");
  ASSERT_EQ(pExecutor->placedOrders.size(), 2U);
  EXPECT_EQ(pExecutor->placedOrders.back().from, MonetaryAmount("600EUR"));
  EXPECT_EQ(pExecutor->placedOrders.back().price, MonetaryAmount("102EUR"));
}

TEST_F(MarketTraderEngineUpdateBuyPriceTest, UnmatchedOrderIsEntirelyPlacedAgain) {
  updatePrice("0EUR", "0SOL");
  ASSERT_EQ(pExecutor->placedOrders.size(), 2U);
  EXPECT_EQ(pExecutor->placedOrders.back().from, MonetaryAmount("1000EUR"));
}

TEST_F(MarketTraderEngineExecutorTest, LastOrderSideIgnoresOrdersWithoutMatch) {
  start({TraderCommand::Place(TradeSide::sell, 50), TraderCommand::Place(TradeSide::sell, 50),
         TraderCommand::Place(TradeSide::buy, 50), TraderCommand::Cancel("3")});
  EXPECT_FALSE(state.lastOrderSide().has_value());

  // Rejected
  pExecutor->placedInfo = MakeOrderInfo("0SOL", "0EUR", true);
  trade(engine, "100", "101");
  EXPECT_FALSE(state.lastOrderSide().has_value());

  // Immediately matched
  pExecutor->placedInfo = MakeOrderInfo("5SOL", "505EUR", true);
  trade(engine, "100", "101");
  EXPECT_EQ(state.lastOrderSide(), TradeSide::sell);

  // Opened, then cancelled
  pExecutor->placedInfo = MakeOrderInfo("0EUR", "0SOL", false);
  trade(engine, "100", "101");
  EXPECT_EQ(state.lastOrderSide(), TradeSide::buy);

  pExecutor->queriedInfo = pExecutor->placedInfo;
  pExecutor->cancelledInfo = MakeOrderInfo("0EUR", "0SOL", true);
  trade(engine, "100", "101");
  EXPECT_EQ(state.lastOrderSide(), TradeSide::sell);
}

// Otherwise the same amount could be traded twice
TEST_F(MarketTraderEngineExecutorTest, OrderIsNotReplacedIfItCannotBeCancelled) {
  start({TraderCommand::Place(TradeSide::sell, 100), TraderCommand::UpdatePrice("1")});

  pExecutor->placedInfo = MakeOrderInfo("0SOL", "0EUR", false);
  pExecutor->queriedInfo = pExecutor->placedInfo;
  pExecutor->cancelledInfo = pExecutor->placedInfo;
  trade(engine, "100", "101");
  trade(engine, "98", "99");

  EXPECT_EQ(pExecutor->nbCancels, 1);
  EXPECT_EQ(pExecutor->placedOrders.size(), 1U);
  ASSERT_EQ(state.openedOrders().size(), 1U);
  EXPECT_EQ(state.openedOrders().front().price(), MonetaryAmount("101EUR"));
}

TEST_F(MarketTraderEngineExecutorTest, StopWaitsForThePositionToBeClosed) {
  start({TraderCommand::Place(TradeSide::buy, 100, PriceStrategy::taker)}, ProfitAndLossBounds{.minPercentage = -10});

  pExecutor->placedInfo = MakeOrderInfo("1000EUR", "10SOL", true);
  pExecutor->base = MonetaryAmount("20SOL");
  pExecutor->quote = MonetaryAmount("0EUR");
  trade(engine, "99", "100");

  // The market order is not matched immediately
  pExecutor->placedInfo = MakeOrderInfo("0SOL", "0EUR", false);
  pExecutor->base = MonetaryAmount("10SOL");
  trade(engine, "70", "71");

  ASSERT_EQ(pExecutor->placedOrders.size(), 2U);
  EXPECT_EQ(pExecutor->placedOrders.back().side, TradeSide::sell);
  EXPECT_EQ(pExecutor->placedOrders.back().priceStrategy, PriceStrategy::taker);
  EXPECT_FALSE(engine.isStopped());

  pExecutor->queriedInfo = MakeOrderInfo("10SOL", "690EUR", true);
  pExecutor->quote = MonetaryAmount("690EUR");
  trade(engine, "70", "71");

  EXPECT_TRUE(engine.isStopped());
  EXPECT_EQ(pExecutor->placedOrders.size(), 2U);
  EXPECT_EQ(engine.finalizeAndComputeResult().quoteAmountDelta(), MonetaryAmount("-310EUR"));
}

class MarketTraderEngineClosePositionTest : public MarketTraderEngineExecutorTest {
 protected:
  static constexpr int kNbMaxUnmatchedOrders = 20;

  // Buys 10 SOL with all the quote amount
  void SetUp() override {
    start({TraderCommand::Place(TradeSide::buy, 100, PriceStrategy::taker)}, ProfitAndLossBounds{.minPercentage = -10});

    pExecutor->placedInfo = MakeOrderInfo("1000EUR", "10SOL", true);
    pExecutor->base = MonetaryAmount("20SOL");
    pExecutor->quote = MonetaryAmount("0EUR");
    trade(engine, "99", "100");
    EXPECT_FALSE(engine.isClosingPosition());
  }

  [[nodiscard]] int nbClosingOrders() const { return static_cast<int>(pExecutor->placedOrders.size()) - 1; }

  const api::OrderInfo unmatchedOpenedInfo = MakeOrderInfo("0SOL", "0EUR", false);
  const api::OrderInfo unmatchedClosedInfo = MakeOrderInfo("0SOL", "0EUR", true);
};

// For instance if the remaining amount is lower than the minimum one of the exchange
TEST_F(MarketTraderEngineClosePositionTest, StopsIfAllClosingOrdersAreRejected) {
  pExecutor->placedInfo = unmatchedClosedInfo;
  for (int turn = 0; turn < kNbMaxUnmatchedOrders; ++turn) {
    trade(engine, "70", "71");
    ASSERT_TRUE(engine.isClosingPosition());
    ASSERT_EQ(nbClosingOrders(), turn + 1);
  }

  trade(engine, "70", "71");
  EXPECT_TRUE(engine.isStopped());
  EXPECT_FALSE(engine.isClosingPosition());
  EXPECT_EQ(nbClosingOrders(), kNbMaxUnmatchedOrders);
}

// The position should not be left on the account because of a temporary issue of the exchange
TEST_F(MarketTraderEngineClosePositionTest, RetriesAfterRejections) {
  pExecutor->placedInfo = unmatchedClosedInfo;
  for (int turn = 0; turn < 3; ++turn) {
    trade(engine, "70", "71");
    ASSERT_FALSE(engine.isStopped());
  }

  pExecutor->placedInfo = MakeOrderInfo("10SOL", "650EUR", true);
  pExecutor->base = MonetaryAmount("10SOL");
  pExecutor->quote = MonetaryAmount("650EUR");
  trade(engine, "65", "66");

  EXPECT_TRUE(engine.isStopped());
  EXPECT_EQ(nbClosingOrders(), 4);
  EXPECT_EQ(engine.finalizeAndComputeResult().quoteAmountDelta(), MonetaryAmount("-350EUR"));
}

// If the placement query fails, the order is considered as opened until we know that it has not been placed
TEST_F(MarketTraderEngineClosePositionTest, StopsIfAllClosingOrdersFail) {
  pExecutor->placedInfo = unmatchedOpenedInfo;
  pExecutor->cancelledInfo = unmatchedOpenedInfo;
  pExecutor->queriedInfo = unmatchedClosedInfo;

  for (int turn = 0; turn < 2 * kNbMaxUnmatchedOrders && !engine.isStopped(); ++turn) {
    trade(engine, "70", "71");
  }

  EXPECT_TRUE(engine.isStopped());
  EXPECT_EQ(nbClosingOrders(), kNbMaxUnmatchedOrders);
}

// The number of orders is not limited as long as they are matched
TEST_F(MarketTraderEngineClosePositionTest, LargePositionIsEntirelySold) {
  static constexpr int kNbOrders = 2 * kNbMaxUnmatchedOrders;

  pExecutor->placedInfo = MakeOrderInfo("0.25SOL", "17.5EUR", true);
  for (int orderPos = 0; orderPos < kNbOrders; ++orderPos) {
    ASSERT_FALSE(engine.isStopped());
    pExecutor->base -= MonetaryAmount("0.25SOL");
    pExecutor->quote += MonetaryAmount("17.5EUR");
    trade(engine, "70", "71", MonetaryAmount("0.25SOL"));
  }

  EXPECT_TRUE(engine.isStopped());
  EXPECT_EQ(nbClosingOrders(), kNbOrders);
  EXPECT_EQ(state.availableBaseAmount(), MonetaryAmount("10SOL"));
}

TEST_F(MarketTraderEngineExecutorTest, FinalizeCancelsTheOpenedOrders) {
  start({TraderCommand::Place(TradeSide::buy, 100)});

  pExecutor->placedInfo = MakeOrderInfo("0EUR", "0SOL", false);
  pExecutor->quote = MonetaryAmount("0EUR");
  trade(engine, "100", "101");

  pExecutor->cancelledInfo = MakeOrderInfo("100EUR", "1SOL", true);
  pExecutor->base = MonetaryAmount("11SOL");
  pExecutor->quote = MonetaryAmount("900EUR");

  const MarketTradingResult result = engine.finalizeAndComputeResult();

  EXPECT_EQ(pExecutor->nbCancels, 1);
  EXPECT_TRUE(state.openedOrders().empty());
  ASSERT_EQ(result.matchedOrders().size(), 1U);
  EXPECT_EQ(result.matchedOrders().front().matchedVolume(), MonetaryAmount("1SOL"));
  EXPECT_EQ(result.quoteAmountDelta(), MonetaryAmount("0EUR"));
}

TEST_F(MarketTraderEngineExecutorTest, TryCancelAllOrdersDoesNotInsist) {
  start({TraderCommand::Place(TradeSide::buy, 100)});

  pExecutor->placedInfo = MakeOrderInfo("0EUR", "0SOL", false);
  pExecutor->cancelledInfo = pExecutor->placedInfo;
  pExecutor->queriedInfo = pExecutor->placedInfo;
  trade(engine, "100", "101");

  EXPECT_FALSE(engine.tryCancelAllOrders());
  EXPECT_EQ(pExecutor->nbCancels, 1);

  pExecutor->cancelledInfo = MakeOrderInfo("0EUR", "0SOL", true);
  EXPECT_TRUE(engine.tryCancelAllOrders());
  EXPECT_TRUE(engine.tryCancelAllOrders());
  EXPECT_EQ(pExecutor->nbCancels, 2);
}

// The orders of an exchange should not stay opened because another exchange does not answer
TEST_F(MarketTraderEngineTest, CancelAllOrdersTriesAllEnginesBeforeRetrying) {
  class LoggingOrderExecutor : public FakeOrderExecutor {
   public:
    LoggingOrderExecutor(char name, int nbFailures, std::string& cancelLog)
        : _cancelLog(cancelLog), _nbFailures(nbFailures), _name(name) {
      placedInfo = MakeOrderInfo("0EUR", "0SOL", false);
      queriedInfo = placedInfo;
      base = MonetaryAmount("10SOL");
      quote = MonetaryAmount("0EUR");
    }

    api::OrderInfo cancelOrder([[maybe_unused]] OrderIdView orderId) override {
      _cancelLog.push_back(_name);
      return MakeOrderInfo("0EUR", "0SOL", ++nbCancels > _nbFailures);
    }

   private:
    std::string& _cancelLog;
    int _nbFailures;
    char _name;
  };

  std::string cancelLog;

  MarketTraderEngine engineA{exchangeConfig, kMarket, MonetaryAmount("10SOL"), MonetaryAmount("1000EUR")};
  MarketTraderEngine engineB{exchangeConfig, kMarket, MonetaryAmount("10SOL"), MonetaryAmount("1000EUR")};
  MarketTraderEngine* const engines[]{&engineA, &engineB};
  for (MarketTraderEngine* pEngine : engines) {
    registerScript(*pEngine, {TraderCommand::Place(TradeSide::buy, 100)});
    pEngine->startLiveMode(ExchangeNameEnum::kraken, ProfitAndLossBounds{},
                           std::make_unique<LoggingOrderExecutor>(pEngine == &engineA ? 'A' : 'B',
                                                                  pEngine == &engineA ? 1 : 0, cancelLog));
    trade(*pEngine, "100", "101");
    ASSERT_EQ(pEngine->marketTraderEngineState().openedOrders().size(), 1U);
  }

  CancelAllOrders(engines);

  EXPECT_EQ(cancelLog, "ABA");
  EXPECT_TRUE(engineA.marketTraderEngineState().openedOrders().empty());
  EXPECT_TRUE(engineB.marketTraderEngineState().openedOrders().empty());
}

// The order may be closed by the exchange whereas its cancel failed
TEST_F(MarketTraderEngineExecutorTest, FinalizeQueriesTheOrderIfCancelFails) {
  start({TraderCommand::Place(TradeSide::buy, 100)});

  pExecutor->placedInfo = MakeOrderInfo("0EUR", "0SOL", false);
  pExecutor->cancelledInfo = pExecutor->placedInfo;
  trade(engine, "100", "101");

  pExecutor->queriedInfo = MakeOrderInfo("1000EUR", "10SOL", true);

  const MarketTradingResult result = engine.finalizeAndComputeResult();

  EXPECT_EQ(pExecutor->nbCancels, 1);
  EXPECT_EQ(pExecutor->nbQueries, 1);
  EXPECT_TRUE(state.openedOrders().empty());
  EXPECT_EQ(result.matchedOrders().size(), 1U);
}

}  // namespace cct
