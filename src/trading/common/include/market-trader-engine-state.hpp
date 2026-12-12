#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <type_traits>

#include "cct_type_traits.hpp"
#include "closed-order.hpp"
#include "exchange-config.hpp"
#include "exchangeprivateapitypes.hpp"
#include "monetaryamount.hpp"
#include "opened-order.hpp"
#include "stringconv.hpp"
#include "timedef.hpp"
#include "tradeinfo.hpp"
#include "trader-command.hpp"
#include "tradeside.hpp"

namespace cct {

/// Contains the mutable state of the market trader engine.
class MarketTraderEngineState {
 public:
  MarketTraderEngineState(MonetaryAmount startAmountBase, MonetaryAmount startAmountQuote);

  MonetaryAmount availableBaseAmount() const { return _availableBaseAmount; }
  MonetaryAmount availableQuoteAmount() const { return _availableQuoteAmount; }

  std::span<const OpenedOrder> openedOrders() const { return _openedOrders; }
  std::span<const ClosedOrder> closedOrders() const { return _closedOrders; }

  /// Returns the side of the last order which is still opened or has been matched, even partially.
  /// Market traders should rely on it instead of their last command to know their position, as a command does not
  /// always lead to an order: it may be rejected by the exchange, or cancelled before any match.
  [[nodiscard]] std::optional<TradeSide> lastOrderSide() const;

  using trivially_relocatable = std::bool_constant<is_trivially_relocatable_v<OpenedOrderVector> &&
                                                   is_trivially_relocatable_v<ClosedOrderVector>>::type;

 private:
  friend class MarketTraderEngine;

  MonetaryAmount computeBuyFrom(TraderCommand traderCommand) const;

  MonetaryAmount computeSellVolume(TraderCommand traderCommand) const;

  void placeBuyOrder(const schema::ExchangeConfig& exchangeConfig, TimePoint placedTime, MonetaryAmount remainingVolume,
                     MonetaryAmount price, MonetaryAmount matchedVolume, MonetaryAmount from,
                     schema::ExchangeTradeFeesConfig::FeeType feeType);

  void placeSellOrder(const schema::ExchangeConfig& exchangeConfig, TimePoint placedTime,
                      MonetaryAmount remainingVolume, MonetaryAmount price, MonetaryAmount matchedVolume,
                      schema::ExchangeTradeFeesConfig::FeeType feeType);

  auto nextOrderId() { return IntegralToString(++_nextOrderId); }

  int32_t lastOrderId() const { return _nextOrderId; }

  /// Update the orders from the status of an order placed by an order executor.
  /// @param order the order before this update
  /// @return the updated closed order, or nullptr if nothing has been matched since the previous update
  const ClosedOrder* updateExecutedOrder(const OpenedOrder& order, const api::OrderInfo& orderInfo,
                                         TimePoint updateTime);

  void adjustOpenedOrderRemainingVolume(const OpenedOrder& matchedOrder, MonetaryAmount newMatchedVolume);

  void countMatchedPart(const schema::ExchangeConfig& exchangeConfig, const OpenedOrder& matchedOrder,
                        MonetaryAmount price, MonetaryAmount newMatchedVolume, TimePoint matchedTime);

  void cancelOpenedOrder(int32_t orderId);

  OpenedOrderVector::const_iterator findOpenedOrder(int32_t orderId);

  void cancelAllOpenedOrders();

  void eraseClosedOpenedOrders(std::span<const OpenedOrder> closedOpenedOrders);

  void adjustAvailableAmountsCancel(const OpenedOrder& openedOrder);

  /// Registers a new simulated order, whose 'matchedVolume' has been immediately matched.
  void addSimulatedOrder(MonetaryAmount matchedVolume, MonetaryAmount remainingVolume, MonetaryAmount price,
                         TimePoint placedTime, TradeSide tradeSide);

  MonetaryAmount _availableBaseAmount;
  MonetaryAmount _availableQuoteAmount;
  OpenedOrderVector _openedOrders;
  ClosedOrderVector _closedOrders;
  int32_t _nextOrderId{};
};
}  // namespace cct