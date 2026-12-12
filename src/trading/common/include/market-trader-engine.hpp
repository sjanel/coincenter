#pragma once

#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <string_view>
#include <type_traits>

#include "abstract-market-trader.hpp"
#include "abstract-order-executor.hpp"
#include "cct_type_traits.hpp"
#include "exchange-config.hpp"
#include "exchange-name-enum.hpp"
#include "exchangeprivateapitypes.hpp"
#include "market-data-view.hpp"
#include "market-order-book-vector.hpp"
#include "market-trader-engine-state.hpp"
#include "market-trading-result.hpp"
#include "market.hpp"
#include "marketorderbook.hpp"
#include "monetaryamount.hpp"
#include "opened-order.hpp"
#include "priceoptionsdef.hpp"
#include "public-trade-vector.hpp"
#include "timedef.hpp"
#include "trade-range-stats.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"
#include "trader-command.hpp"
#include "tradeside.hpp"

namespace cct {

/// Profit and loss for which a market trader engine should stop, in percentage of the value of its start amounts.
/// There is no limit by default.
struct ProfitAndLossBounds {
  int minPercentage{std::numeric_limits<int>::min()};
  int maxPercentage{std::numeric_limits<int>::max()};
};

class MarketTraderEngine {
 public:
  /// Creates a market trader engine with given start amounts, which should be in the base and quote currencies of the
  /// market, otherwise an exception is thrown.
  MarketTraderEngine(const schema::ExchangeConfig& exchangeConfig, Market market, MonetaryAmount startAmountBase,
                     MonetaryAmount startAmountQuote);

  Market market() const { return _market; }

  void registerMarketTrader(std::unique_ptr<AbstractMarketTrader> marketTrader);

  /// Switches from replay to live trading. It should be called before the first call to 'tradeRange'.
  /// @param exchangeNameEnum exchange providing the market data, for the logs
  /// @param profitAndLossBounds when the profit and loss goes out of these bounds, the engine cancels its opened
  /// orders, sells at market price the base amount that it has bought, and stops.
  /// @param orderExecutor executes the orders of this engine. They are simulated if it is not provided.
  void startLiveMode(ExchangeNameEnum exchangeNameEnum, ProfitAndLossBounds profitAndLossBounds,
                     std::unique_ptr<AbstractOrderExecutor> orderExecutor = nullptr);

  /// Tells whether the engine stopped to trade because its profit and loss went out of its bounds.
  [[nodiscard]] bool isStopped() const { return _status == Status::kStopped; }

  /// Tells whether the profit and loss went out of its bounds, and the engine has not finished to sell what it bought.
  [[nodiscard]] bool isClosingPosition() const { return _status == Status::kClosingPosition; }

  TradeRangeStats validateRange(MarketOrderBookVector& marketOrderBooks, PublicTradeVector& publicTrades);

  TradeRangeStats validateRange(MarketOrderBookVector&& marketOrderBooks, PublicTradeVector&& publicTrades);

  /// Gives the new market data to the registered market trader, and executes its commands.
  /// Order books without both bids and asks are ignored, and counted as errors in the returned stats.
  /// The engine keeps the order books needed by the market trader between two calls: its decisions do not depend on how
  /// the order books are split into successive calls.
  TradeRangeStats tradeRange(MarketOrderBookVector&& marketOrderBooks, PublicTradeVector&& publicTrades);

  [[nodiscard]] const MarketTraderEngineState& marketTraderEngineState() const { return _marketTraderEngineState; }

  /// Attempts once to cancel all opened orders.
  /// @return true if there are no more opened orders. Always the case when orders are simulated.
  bool tryCancelAllOrders();

  /// Attempts once to cancel all opened orders and computes the result. Orders that are still opened are logged.
  MarketTradingResult finalizeAndComputeResult();

  using trivially_relocatable = std::bool_constant<
      is_trivially_relocatable_v<MarketOrderBook> && is_trivially_relocatable_v<MarketOrderBookVector> &&
      is_trivially_relocatable_v<OpenedOrderVector> && is_trivially_relocatable_v<MarketTraderEngineState>>::type;

 private:
  enum class Status : int8_t {
    kTrading,
    kClosingPosition,  // out of the profit and loss bounds, selling the base amount bought by the engine
    kStopped
  };

  struct NewOrder {
    MonetaryAmount from;
    MonetaryAmount volume;
    MonetaryAmount price;
    MonetaryAmount matchedVolume;  // immediately matched volume when simulated
    TradeSide side;
    PriceStrategy priceStrategy;
  };

  void buy(const MarketOrderBook& marketOrderBook, MonetaryAmount from, PriceStrategy priceStrategy);
  void sell(const MarketOrderBook& marketOrderBook, MonetaryAmount volume, PriceStrategy priceStrategy);

  void placeOrder(const NewOrder& newOrder, TimePoint placedTime);

  void updatePrice(const MarketOrderBook& marketOrderBook, TraderCommand traderCommand);

  void cancelCommand(int32_t orderId);

  /// Returns the volume that has not been matched, 0 if the order could not be cancelled.
  MonetaryAmount cancelOrder(int32_t orderId);

  /// Returns the volume of a real order that has not been matched, from its final traded amounts.
  [[nodiscard]] MonetaryAmount computeUnmatchedVolume(const OpenedOrder& order,
                                                      const TradedAmounts& tradedAmounts) const;

  void cancelAllOrders();

  void checkOpenedOrdersMatching(const MarketOrderBook& marketOrderBook);

  /// Update the orders placed by the order executor with their current status.
  void queryExecutedOrders(TimePoint queryTime);

  void updateExecutedOrder(const OpenedOrder& order, const api::OrderInfo& orderInfo, TimePoint updateTime);

  void executeMarketTraderCommand(const MarketOrderBook& marketOrderBook, const MarketDataView& marketDataView);

  /// Computes the profit and loss in quote currency if all opened orders were cancelled.
  [[nodiscard]] MonetaryAmount computeProfitAndLoss(const MarketOrderBook& marketOrderBook) const;

  [[nodiscard]] bool isProfitAndLossOutOfBounds(const MarketOrderBook& marketOrderBook) const;

  /// Sells the base amount bought by the engine. May need several turns.
  void closePosition(const MarketOrderBook& marketOrderBook);

  void logOrder(std::string_view action, int32_t orderId, TradeSide tradeSide, MonetaryAmount volume,
                MonetaryAmount price) const;

  /// Returns the order books needed by the market trader for the turn of the order book at given position, included.
  /// Should be called with increasing positions.
  std::span<const MarketOrderBook> advanceHistory(MarketOrderBookVector::size_type orderBookPos);

  /// Frees the order books which are older than the current history.
  void dropObsoleteMarketOrderBooks();

  MonetaryAmount _startAmountBase;
  MonetaryAmount _startAmountQuote;
  const schema::ExchangeConfig& _exchangeConfig;
  std::unique_ptr<AbstractMarketTrader> _marketTrader;
  std::unique_ptr<AbstractOrderExecutor> _orderExecutor;  // orders are simulated if null
  Market _market;
  MarketTraderEngineState _marketTraderEngineState;
  OpenedOrderVector _newlyClosedOrders;
  MarketOrderBookVector _marketOrderBooks;            // kept between two calls to 'tradeRange'
  MarketOrderBookVector::size_type _historyBegPos{};  // in _marketOrderBooks, previous ones are not needed anymore
  MarketOrderBook _lastMarketOrderBook;
  MonetaryAmount _startValue;  // value of the start amounts in quote currency at the first order book
  ProfitAndLossBounds _profitAndLossBounds;
  MonetaryAmount _lastClosingAmount;  // bought amount at the last order placed to close the position
  int _nbUnmatchedClosingOrders{};    // number of successive orders to close the position without any match
  Status _status{Status::kTrading};
  ExchangeNameEnum _exchangeNameEnum{};  // only relevant in live mode
  bool _isLive{};
};

/// Cancels the opened orders of all given engines. Insists if some of them cannot be cancelled, but all engines are
/// tried before any retry: the issues of one exchange do not delay the cancel of the orders on the other ones.
void CancelAllOrders(std::span<MarketTraderEngine* const> marketTraderEngines);

}  // namespace cct