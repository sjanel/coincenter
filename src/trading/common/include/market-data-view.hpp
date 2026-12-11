#pragma once

#include <span>

#include "marketorderbook.hpp"
#include "publictrade.hpp"

namespace cct {

/// A class providing a view to current and historical market data for the market trader.
class MarketDataView {
 public:
  /// Get a reference to last (current for this turn) market order book
  const MarketOrderBook& currentMarketOrderBook() const { return _orderBooks.back(); }

  /// Get a span of historical market order books (including current / last one), in chronological order.
  /// It goes back to the last order book that is at least 'AbstractMarketTrader::historyDuration' old, or to the first
  /// one received if there is not enough data yet (at the start of the market trader engine, or after a hole in the
  /// data longer than this duration).
  std::span<const MarketOrderBook> pastMarketOrderBooks() const { return _orderBooks; }

  /// Get a span of all new public trades that occurred before last (current for this turn) market order book that have
  /// not been seen before.
  std::span<const PublicTrade> currentPublicTrades() const { return {_pCurrentTradesBeg, _pCurrentTradesEnd}; }

  /// Get a span of all public trades since the start of the market trader engine (including current / last ones).
  std::span<const PublicTrade> pastPublicTrades() const { return {_pPublicTradesBeg, _pCurrentTradesEnd}; }

 private:
  friend class MarketTraderEngine;

  MarketDataView(const PublicTrade* pPublicTradesBeg, const PublicTrade* pPublicTradesEnd) noexcept;

  /// Moves to next turn.
  /// @param orderBooks the history of order books for this turn, the last one being the current one
  void advance(std::span<const MarketOrderBook> orderBooks);

  std::span<const MarketOrderBook> _orderBooks;
  const PublicTrade* _pPublicTradesBeg;
  const PublicTrade* _pPublicTradesEnd;

  const PublicTrade* _pCurrentTradesBeg;
  const PublicTrade* _pCurrentTradesEnd;
};

}  // namespace cct