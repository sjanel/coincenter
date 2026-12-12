#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <type_traits>

#include "abstract-market-trader.hpp"
#include "cct_type_traits.hpp"
#include "exchange-config.hpp"
#include "exchangeprivateapitypes.hpp"
#include "market-order-book-vector.hpp"
#include "market-trader-engine-state.hpp"
#include "market-trading-result.hpp"
#include "market.hpp"
#include "marketorderbook.hpp"
#include "monetaryamount.hpp"
#include "public-trade-vector.hpp"
#include "trade-range-stats.hpp"
#include "trader-command.hpp"

namespace cct {

class MarketTraderEngine {
 public:
  /// Creates a market trader engine with given start amounts, which should be in the base and quote currencies of the
  /// market, otherwise an exception is thrown.
  MarketTraderEngine(const schema::ExchangeConfig& exchangeConfig, Market market, MonetaryAmount startAmountBase,
                     MonetaryAmount startAmountQuote);

  Market market() const { return _market; }

  void registerMarketTrader(std::unique_ptr<AbstractMarketTrader> marketTrader);

  TradeRangeStats validateRange(MarketOrderBookVector& marketOrderBooks, PublicTradeVector& publicTrades);

  TradeRangeStats validateRange(MarketOrderBookVector&& marketOrderBooks, PublicTradeVector&& publicTrades);

  /// Gives the new market data to the registered market trader, and executes its commands.
  /// Order books without both bids and asks are ignored, and counted as errors in the returned stats.
  /// The engine keeps the order books needed by the market trader between two calls: its decisions do not depend on how
  /// the order books are split into successive calls.
  TradeRangeStats tradeRange(MarketOrderBookVector&& marketOrderBooks, PublicTradeVector&& publicTrades);

  [[nodiscard]] const MarketTraderEngineState& marketTraderEngineState() const { return _marketTraderEngineState; }

  MarketTradingResult finalizeAndComputeResult();

  using trivially_relocatable = std::bool_constant<
      is_trivially_relocatable_v<MarketOrderBook> && is_trivially_relocatable_v<MarketOrderBookVector> &&
      is_trivially_relocatable_v<OpenedOrderVector> && is_trivially_relocatable_v<MarketTraderEngineState>>::type;

 private:
  void buy(const MarketOrderBook& marketOrderBook, MonetaryAmount from, PriceStrategy priceStrategy);
  void sell(const MarketOrderBook& marketOrderBook, MonetaryAmount volume, PriceStrategy priceStrategy);

  void updatePrice(const MarketOrderBook& marketOrderBook, TraderCommand traderCommand);

  void cancelCommand(int32_t orderId);

  void checkOpenedOrdersMatching(const MarketOrderBook& marketOrderBook);

  /// Returns the order books needed by the market trader for the turn of the order book at given position, included.
  /// Should be called with increasing positions.
  std::span<const MarketOrderBook> advanceHistory(MarketOrderBookVector::size_type orderBookPos);

  /// Frees the order books which are older than the current history.
  void dropObsoleteMarketOrderBooks();

  MonetaryAmount _startAmountBase;
  MonetaryAmount _startAmountQuote;
  const schema::ExchangeConfig& _exchangeConfig;
  std::unique_ptr<AbstractMarketTrader> _marketTrader;
  Market _market;
  MarketTraderEngineState _marketTraderEngineState;
  OpenedOrderVector _newlyClosedOrders;
  MarketOrderBookVector _marketOrderBooks;            // kept between two calls to 'tradeRange'
  MarketOrderBookVector::size_type _historyBegPos{};  // in _marketOrderBooks, previous ones are not needed anymore
  MarketOrderBook _lastMarketOrderBook;
};
}  // namespace cct