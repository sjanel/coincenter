#pragma once

#include <span>
#include <string_view>

#include "binance-schema.hpp"
#include "monetaryamount.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"

namespace cct::api {

/// Tells whether an order with given status is closed: its traded amounts will not evolve anymore, but they are not
/// necessarily empty or complete. For instance, a market order is 'EXPIRED' if it could only be partially matched.
bool IsBinanceOrderClosed(std::string_view status);

/// Computes the amounts traded by an order since its placement, fees deduced.
/// @param orderTrades the trades of this order only
/// @param executedQty total matched volume returned in the status of the order
/// @param cummulativeQuoteQty total matched amount in quote currency returned in the status of the order
/// Trades may be published later than the status of the order. The missing part is then computed from the status,
/// without its fees which are not known, so that a closed order does not lose a part of its traded amounts.
TradedAmounts ComputeBinanceTradedAmounts(const TradeContext& tradeContext,
                                          std::span<const schema::binance::V3NewOrderFills> orderTrades,
                                          MonetaryAmount executedQty, MonetaryAmount cummulativeQuoteQty);

}  // namespace cct::api
