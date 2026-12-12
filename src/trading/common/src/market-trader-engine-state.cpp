#include "market-trader-engine-state.hpp"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>

#include "abstract-order-executor.hpp"
#include "cct_exception.hpp"
#include "closed-order.hpp"
#include "exchange-config.hpp"
#include "exchange-tradefees-config.hpp"
#include "monetaryamount.hpp"
#include "opened-order.hpp"
#include "stringconv.hpp"
#include "timedef.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"
#include "trader-command.hpp"
#include "tradeside.hpp"

namespace cct {
MarketTraderEngineState::MarketTraderEngineState(MonetaryAmount startAmountBase, MonetaryAmount startAmountQuote)
    : _availableBaseAmount(startAmountBase), _availableQuoteAmount(startAmountQuote) {}

std::optional<TradeSide> MarketTraderEngineState::lastOrderSide() const {
  std::optional<TradeSide> lastSide;
  int32_t lastId = 0;
  const auto updateLastSide = [&lastSide, &lastId](const auto& order) {
    // Orders are not sorted by identifier, as the closed ones are sorted by the time of their first match
    const auto orderId = StringToIntegral<int32_t>(order.id());
    if (orderId > lastId) {
      lastId = orderId;
      lastSide = order.side();
    }
  };
  std::ranges::for_each(_openedOrders, updateLastSide);
  std::ranges::for_each(_closedOrders, updateLastSide);
  return lastSide;
}

MonetaryAmount MarketTraderEngineState::computeBuyFrom(TraderCommand traderCommand) const {
  return (_availableQuoteAmount * traderCommand.amountIntensityPercentage()) / 100;
}

MonetaryAmount MarketTraderEngineState::computeSellVolume(TraderCommand traderCommand) const {
  return (_availableBaseAmount * traderCommand.amountIntensityPercentage()) / 100;
}

void MarketTraderEngineState::placeBuyOrder(const schema::ExchangeConfig& exchangeConfig, TimePoint placedTime,
                                            MonetaryAmount remainingVolume, MonetaryAmount price,
                                            MonetaryAmount matchedVolume, MonetaryAmount from,
                                            schema::ExchangeTradeFeesConfig::FeeType feeType) {
  _availableBaseAmount += exchangeConfig.tradeFees.applyFee(matchedVolume, feeType);
  _availableQuoteAmount -= from;

  addSimulatedOrder(matchedVolume, remainingVolume, price, placedTime, TradeSide::buy);
}

void MarketTraderEngineState::placeSellOrder(const schema::ExchangeConfig& exchangeConfig, TimePoint placedTime,
                                             MonetaryAmount remainingVolume, MonetaryAmount price,
                                             MonetaryAmount matchedVolume,
                                             schema::ExchangeTradeFeesConfig::FeeType feeType) {
  _availableBaseAmount -= (remainingVolume + matchedVolume);
  _availableQuoteAmount += exchangeConfig.tradeFees.applyFee(matchedVolume.toNeutral() * price, feeType);

  addSimulatedOrder(matchedVolume, remainingVolume, price, placedTime, TradeSide::sell);
}

void MarketTraderEngineState::addSimulatedOrder(MonetaryAmount matchedVolume, MonetaryAmount remainingVolume,
                                                MonetaryAmount price, TimePoint placedTime, TradeSide tradeSide) {
  const auto orderId = nextOrderId();

  // A partially matched order is both in the closed and opened orders, its next matched parts will be merged into the
  // closed one. Otherwise its first part would be lost.
  if (matchedVolume != 0 || remainingVolume == 0) {
    _closedOrders.emplace_back(orderId, matchedVolume, price, placedTime, placedTime, tradeSide);
  }
  if (remainingVolume != 0) {
    _openedOrders.emplace_back(orderId, matchedVolume, remainingVolume, price, placedTime, tradeSide);
  }
}

void MarketTraderEngineState::adjustOpenedOrderRemainingVolume(const OpenedOrder& matchedOrder,
                                                               MonetaryAmount newMatchedVolume) {
  auto openedOrderIt = std::ranges::find_if(
      _openedOrders, [&matchedOrder](const auto& openedOrder) { return matchedOrder.id() == openedOrder.id(); });

  *openedOrderIt = OpenedOrder(matchedOrder.id(), matchedOrder.matchedVolume() + newMatchedVolume,
                               matchedOrder.remainingVolume() - newMatchedVolume, matchedOrder.price(),
                               matchedOrder.placedTime(), matchedOrder.side());
}

void MarketTraderEngineState::countMatchedPart(const schema::ExchangeConfig& exchangeConfig,
                                               const OpenedOrder& matchedOrder, MonetaryAmount price,
                                               MonetaryAmount newMatchedVolume, TimePoint matchedTime) {
  switch (matchedOrder.side()) {
    case TradeSide::buy:
      _availableBaseAmount +=
          exchangeConfig.tradeFees.applyFee(newMatchedVolume, schema::ExchangeTradeFeesConfig::FeeType::Maker);
      break;
    case TradeSide::sell:
      _availableQuoteAmount += exchangeConfig.tradeFees.applyFee(newMatchedVolume.toNeutral() * price,
                                                                 schema::ExchangeTradeFeesConfig::FeeType::Maker);
      break;
    default:
      throw exception("Unknown trade side {}", static_cast<int>(matchedOrder.side()));
  }

  ClosedOrder newClosedOrder(matchedOrder.id(), newMatchedVolume, price, matchedOrder.placedTime(), matchedTime,
                             matchedOrder.side());

  auto closedOrderIt =
      std::ranges::find_if(_closedOrders.rbegin(), _closedOrders.rend(),
                           [&matchedOrder](const auto& closedOrder) { return closedOrder.id() == matchedOrder.id(); });
  if (closedOrderIt != _closedOrders.rend()) {
    *closedOrderIt = closedOrderIt->mergeWith(newClosedOrder);
  } else {
    _closedOrders.push_back(std::move(newClosedOrder));
  }
}

const ClosedOrder* MarketTraderEngineState::updateExecutedOrder(const OpenedOrder& order,
                                                                const api::OrderInfo& orderInfo, TimePoint updateTime) {
  const auto hasSameId = [&order](const auto& other) { return other.id() == order.id(); };

  const TradedAmounts& tradedAmounts = orderInfo.tradedAmounts;
  const MonetaryAmount matchedVolume = MatchedVolume(order.side(), tradedAmounts);

  const ClosedOrder* pUpdatedClosedOrder = nullptr;
  if (matchedVolume != 0 && matchedVolume != order.matchedVolume()) {
    const MonetaryAmount quoteAmount = order.side() == TradeSide::sell ? tradedAmounts.to : tradedAmounts.from;
    ClosedOrder closedOrder(order.id(), matchedVolume, quoteAmount / matchedVolume.toNeutral(), order.placedTime(),
                            updateTime, order.side());

    // Traded amounts are the total of the order, so the new closed order replaces the previous one
    const auto closedOrderIt = std::ranges::find_if(_closedOrders.rbegin(), _closedOrders.rend(), hasSameId);
    if (closedOrderIt == _closedOrders.rend()) {
      pUpdatedClosedOrder = &_closedOrders.emplace_back(std::move(closedOrder));
    } else {
      *closedOrderIt = std::move(closedOrder);
      pUpdatedClosedOrder = &*closedOrderIt;
    }
  }

  const auto openedOrderIt = std::ranges::find_if(_openedOrders, hasSameId);
  if (orderInfo.isClosed) {
    if (openedOrderIt != _openedOrders.end()) {
      _openedOrders.erase(openedOrderIt);
    }
  } else {
    // The matched volume may be larger than the original one if the order is matched at a better price than expected
    const MonetaryAmount zeroVolume(0, order.market().base());
    const MonetaryAmount remainingVolume = std::max(order.originalVolume() - matchedVolume, zeroVolume);
    OpenedOrder openedOrder(order.id(), zeroVolume + matchedVolume, remainingVolume, order.price(), order.placedTime(),
                            order.side());
    if (openedOrderIt == _openedOrders.end()) {
      _openedOrders.push_back(std::move(openedOrder));
    } else {
      *openedOrderIt = std::move(openedOrder);
    }
  }

  return pUpdatedClosedOrder;
}

void MarketTraderEngineState::cancelOpenedOrder(int32_t orderId) {
  const auto orderIdIt = findOpenedOrder(orderId);
  adjustAvailableAmountsCancel(*orderIdIt);
  _openedOrders.erase(orderIdIt);
}

OpenedOrderVector::const_iterator MarketTraderEngineState::findOpenedOrder(int32_t orderId) {
  const auto orderIdIt = std::ranges::find_if(_openedOrders, [orderId](const OpenedOrder& openedOrder) {
    return StringToIntegral<int32_t>(openedOrder.id()) == orderId;
  });
  if (orderIdIt == _openedOrders.end()) {
    throw exception("Unable to find opened order id {}", orderId);
  }
  return orderIdIt;
}

void MarketTraderEngineState::cancelAllOpenedOrders() {
  std::ranges::for_each(_openedOrders,
                        [this](const OpenedOrder& openedOrder) { this->adjustAvailableAmountsCancel(openedOrder); });
  _openedOrders.clear();
}

void MarketTraderEngineState::adjustAvailableAmountsCancel(const OpenedOrder& openedOrder) {
  switch (openedOrder.side()) {
    case TradeSide::buy:
      _availableQuoteAmount += openedOrder.remainingVolume().toNeutral() * openedOrder.price();
      break;
    case TradeSide::sell:
      _availableBaseAmount += openedOrder.remainingVolume();
      break;
    default:
      throw exception("Unknown trade side {}", static_cast<int>(openedOrder.side()));
  }
}

void MarketTraderEngineState::eraseClosedOpenedOrders(std::span<const OpenedOrder> closedOpenedOrders) {
  const auto [first, last] = std::ranges::remove_if(_openedOrders, [closedOpenedOrders](const auto& openedOrder) {
    return std::ranges::any_of(closedOpenedOrders, [&openedOrder](const auto& closedOpenedOrder) {
      return openedOrder.id() == closedOpenedOrder.id();
    });
  });
  _openedOrders.erase(first, last);
}

}  // namespace cct