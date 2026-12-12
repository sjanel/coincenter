#pragma once

#include "monetaryamount.hpp"
#include "orderid.hpp"
#include "priceoptionsdef.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"
#include "tradeside.hpp"

namespace cct {

/// Returns the matched volume (always in base currency) of an order with given traded amounts.
inline MonetaryAmount MatchedVolume(TradeSide tradeSide, const TradedAmounts& tradedAmounts) {
  return tradeSide == TradeSide::sell ? tradedAmounts.from : tradedAmounts.to;
}

/// Executes the orders of a market trader engine, instead of simulating them.
/// Returned 'OrderInfo's contain all the amounts traded since the placement of the order, fees deduced.
/// Methods should not throw if an exchange query fails: the order is then returned with its last known status, as it
/// may still be opened.
class AbstractOrderExecutor {
 public:
  virtual ~AbstractOrderExecutor() = default;

  /// Amounts that can be used for new orders (amounts reserved by the opened orders are excluded).
  [[nodiscard]] virtual MonetaryAmount availableBaseAmount() const = 0;
  [[nodiscard]] virtual MonetaryAmount availableQuoteAmount() const = 0;

  /// Places a new order without waiting for it to be matched.
  /// @param orderId the identifier of the order in the engine, to be given to the other methods
  /// @param from amount to trade, in the base currency for a sell, in the quote currency for a buy
  /// @return a closed order without any traded amount if it has been rejected
  virtual api::OrderInfo placeOrder(OrderIdView orderId, TradeSide tradeSide, MonetaryAmount from, MonetaryAmount price,
                                    PriceStrategy priceStrategy) = 0;

  virtual api::OrderInfo queryOrder(OrderIdView orderId) = 0;

  virtual api::OrderInfo cancelOrder(OrderIdView orderId) = 0;
};

}  // namespace cct
