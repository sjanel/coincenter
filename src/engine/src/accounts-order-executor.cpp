#include "accounts-order-executor.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <exception>
#include <limits>
#include <numeric>
#include <string_view>
#include <utility>

#include "balanceportfolio.hpp"
#include "cct_exception.hpp"
#include "cct_invalid_argument_exception.hpp"
#include "cct_log.hpp"
#include "cct_smallvector.hpp"
#include "closed-order.hpp"
#include "currencycode.hpp"
#include "enum-string.hpp"
#include "exchange-names.hpp"
#include "exchange.hpp"
#include "exchangename.hpp"
#include "exchangeprivateapi.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "opened-order.hpp"
#include "orderid.hpp"
#include "ordersconstraints.hpp"
#include "priceoptions.hpp"
#include "priceoptionsdef.hpp"
#include "queryresulttypes.hpp"
#include "timedef.hpp"
#include "tradedamounts.hpp"
#include "tradedefinitions.hpp"
#include "tradeinfo.hpp"
#include "tradeoptions.hpp"
#include "tradeside.hpp"

namespace cct {

namespace {
/// Some exchanges cancel the order by themselves after this time, which is useful if the program unexpectedly stops.
constexpr Duration kMaxOrderLifetime = std::chrono::hours(24);

/// Maximum difference between our clock and the one of the exchange.
constexpr Duration kMaxClockDifference = seconds(5);

/// Bounds of the volume of an order on the exchange compared to the requested one, to recognize it.
/// The exchange may truncate it to a multiple of its minimum volume (by at most half of it), deduce the fees, or match
/// slightly more if the price of a market order is better than expected.
constexpr double kMinVolumeRatio = 0.49;
constexpr double kMaxVolumeRatio = 1.1;

/// Maximum relative difference between the requested price of a limit order and the one on the exchange, which may be
/// rounded, or be the average matched price.
constexpr double kMaxPriceRatioDifference = 0.05;

/// Set by the exchanges if no order id could be retrieved.
constexpr std::string_view kUndefinedOrderId = "UndefinedId";

MonetaryAmount& AvailableFromAmount(AccountsOrderExecutor::Account& account, TradeSide tradeSide) {
  return tradeSide == TradeSide::sell ? account.availableBaseAmount : account.availableQuoteAmount;
}

MonetaryAmount& AvailableToAmount(AccountsOrderExecutor::Account& account, TradeSide tradeSide) {
  return tradeSide == TradeSide::sell ? account.availableQuoteAmount : account.availableBaseAmount;
}

double Ratio(MonetaryAmount amount, MonetaryAmount reference) { return amount.toDouble() / reference.toDouble(); }

/// Volume and price of an opened market order are not reliable: depending on the exchange, they are missing, or
/// contain the amount in quote currency.
bool IsVolumeConsistent(const OpenedOrder& order, MonetaryAmount volume, bool isMarketOrder) {
  if (isMarketOrder) {
    return true;
  }
  const double ratio = Ratio(order.originalVolume(), volume);
  return ratio >= kMinVolumeRatio && ratio <= kMaxVolumeRatio;
}

/// A closed order may have been partially matched only.
bool IsVolumeConsistent(const ClosedOrder& order, MonetaryAmount volume, [[maybe_unused]] bool isMarketOrder) {
  return order.matchedVolume() > 0 && Ratio(order.matchedVolume(), volume) <= kMaxVolumeRatio;
}

/// Splits an amount between several elements, starting by the ones with the largest available amounts.
/// @param getAvailableAmount returns the available amount of an element
/// @param useAmount called with each selected element and its non zero part of the amount
/// @return the remaining amount which is not available
template <class Range, class GetAvailableAmount, class UseAmount>
MonetaryAmount SplitAmount(MonetaryAmount amount, Range& elements, GetAvailableAmount getAvailableAmount,
                           UseAmount useAmount) {
  SmallVector<decltype(&*elements.begin()), kTypicalNbPrivateAccounts> sortedElements;
  for (auto& element : elements) {
    sortedElements.push_back(&element);
  }
  std::ranges::stable_sort(sortedElements, [&getAvailableAmount](auto* pLhs, auto* pRhs) {
    return getAvailableAmount(*pLhs) > getAvailableAmount(*pRhs);
  });

  for (auto* pElement : sortedElements) {
    const MonetaryAmount usedAmount = std::min(amount, getAvailableAmount(*pElement));
    if (usedAmount <= 0) {
      break;
    }
    useAmount(*pElement, usedAmount);
    amount -= usedAmount;
  }
  return amount;
}
}  // namespace

AccountsOrderExecutor::AccountsOrderExecutor(Market market, AccountVector accounts, Duration unknownOrderDelay)
    : _accounts(std::move(accounts)), _unknownOrderDelay(unknownOrderDelay), _market(market) {}

MonetaryAmount AccountsOrderExecutor::availableBaseAmount() const {
  return std::accumulate(_accounts.begin(), _accounts.end(), MonetaryAmount(0, _market.base()),
                         [](MonetaryAmount sum, const Account& account) { return sum + account.availableBaseAmount; });
}

MonetaryAmount AccountsOrderExecutor::availableQuoteAmount() const {
  return std::accumulate(_accounts.begin(), _accounts.end(), MonetaryAmount(0, _market.quote()),
                         [](MonetaryAmount sum, const Account& account) { return sum + account.availableQuoteAmount; });
}

api::OrderInfo AccountsOrderExecutor::placeOrder(OrderIdView orderId, TradeSide tradeSide, MonetaryAmount from,
                                                 MonetaryAmount price, PriceStrategy priceStrategy) {
  const auto [orderIt, isInserted] = _openedOrders.emplace(orderId, AccountOrderVector{});
  if (!isInserted) {
    throw exception("Order {} has already been placed", orderId);
  }

  SplitAmount(
      from, _accounts, [tradeSide](Account& account) { return AvailableFromAmount(account, tradeSide); },
      [&](Account& account, MonetaryAmount accountFrom) {
        const auto accountPos = static_cast<AccountVector::size_type>(&account - _accounts.data());
        orderIt->second.push_back(placeAccountOrder(accountPos, tradeSide, accountFrom, price, priceStrategy));
      });

  return aggregate(orderIt);
}

api::OrderInfo AccountsOrderExecutor::queryOrder(OrderIdView orderId) {
  const auto orderIt = _openedOrders.find(OrderId(orderId));
  if (orderIt == _openedOrders.end()) {
    throw exception("Unknown opened order {}", orderId);
  }
  for (AccountOrder& accountOrder : orderIt->second) {
    queryAccountOrder(accountOrder);
  }
  return aggregate(orderIt);
}

api::OrderInfo AccountsOrderExecutor::cancelOrder(OrderIdView orderId) {
  const auto orderIt = _openedOrders.find(OrderId(orderId));
  if (orderIt == _openedOrders.end()) {
    throw exception("Unknown opened order {}", orderId);
  }
  for (AccountOrder& accountOrder : orderIt->second) {
    cancelAccountOrder(accountOrder);
  }
  return aggregate(orderIt);
}

AccountsOrderExecutor::AccountOrder AccountsOrderExecutor::placeAccountOrder(AccountVector::size_type accountPos,
                                                                             TradeSide tradeSide, MonetaryAmount from,
                                                                             MonetaryAmount price,
                                                                             PriceStrategy priceStrategy) {
  Account& account = _accounts[accountPos];

  AccountOrder accountOrder;
  accountOrder.from = from;
  accountOrder.placedTime = Clock::now();
  accountOrder.accountPos = accountPos;
  accountOrder.tradeContext.market = _market;
  accountOrder.tradeContext.side = tradeSide;
  accountOrder.tradeContext.userRef =
      static_cast<api::UserRefInt>(TimestampToSecondsSinceEpoch(accountOrder.placedTime) %
                                   static_cast<int64_t>(std::numeric_limits<api::UserRefInt>::max()));
  accountOrder.orderInfo.tradedAmounts =
      TradedAmounts(accountOrder.tradeContext.fromCur(), accountOrder.tradeContext.toCur());

  // Reserve the amount until the order is closed
  AvailableFromAmount(account, tradeSide) -= from;

  // The price is already computed by the caller, a nibble order is then a standard limit order
  const PriceOptions priceOptions(priceStrategy == PriceStrategy::taker ? PriceStrategy::taker : PriceStrategy::maker);
  const api::TradeInfo tradeInfo{accountOrder.tradeContext, TradeOptions(priceOptions, TradeTimeoutAction::cancel,
                                                                         TradeMode::real, kMaxOrderLifetime)};
  const MonetaryAmount volume = tradeSide == TradeSide::sell ? from : MonetaryAmount(from / price, _market.base());

  accountOrder.volume = volume;
  accountOrder.price = priceStrategy == PriceStrategy::taker ? MonetaryAmount(0, _market.quote()) : price;

  api::ExchangePrivate& exchangePrivate = *account.pExchangePrivate;

  log::info("Place real {} order of {} @ {} on {}", EnumToString(tradeSide), volume, price,
            exchangePrivate.exchangeName());

  try {
    api::PlaceOrderInfo placeOrderInfo = exchangePrivate.placeOrder(from, volume, price, tradeInfo);

    if (placeOrderInfo.orderId != kUndefinedOrderId) {
      accountOrder.exchangeOrderId = std::move(placeOrderInfo.orderId);
      _exchangeOrderIds.insert(accountOrder.exchangeOrderId);
    }
    updateAccountOrder(accountOrder, placeOrderInfo.orderInfo);
  } catch (const std::exception& e) {
    log::error("Unable to place {} order of {} @ {} on {}: {}", EnumToString(tradeSide), volume, price,
               exchangePrivate.exchangeName(), e.what());
  }

  return accountOrder;
}

void AccountsOrderExecutor::queryAccountOrder(AccountOrder& accountOrder) {
  if (accountOrder.orderInfo.isClosed) {
    return;
  }

  api::ExchangePrivate& exchangePrivate = *_accounts[accountOrder.accountPos].pExchangePrivate;

  try {
    if (accountOrder.exchangeOrderId.empty()) {
      accountOrder.exchangeOrderId = findUnknownOrder(accountOrder);
      if (accountOrder.exchangeOrderId.empty()) {
        if (Clock::now() >= accountOrder.placedTime + _unknownOrderDelay) {
          log::warn("No order has been placed on {}, release {}", exchangePrivate.exchangeName(), accountOrder.from);
          updateAccountOrder(accountOrder, api::OrderInfo{accountOrder.orderInfo.tradedAmounts, true});
        }
        return;
      }
      _exchangeOrderIds.insert(accountOrder.exchangeOrderId);
    }

    updateAccountOrder(accountOrder,
                       exchangePrivate.queryOrderInfo(accountOrder.exchangeOrderId, accountOrder.tradeContext));
  } catch (const std::exception& e) {
    log::error("Unable to query order '{}' on {}: {}", accountOrder.exchangeOrderId, exchangePrivate.exchangeName(),
               e.what());
  }
}

void AccountsOrderExecutor::cancelAccountOrder(AccountOrder& accountOrder) {
  if (accountOrder.exchangeOrderId.empty()) {
    queryAccountOrder(accountOrder);
  }
  if (accountOrder.orderInfo.isClosed || accountOrder.exchangeOrderId.empty()) {
    return;
  }

  api::ExchangePrivate& exchangePrivate = *_accounts[accountOrder.accountPos].pExchangePrivate;

  try {
    updateAccountOrder(accountOrder,
                       exchangePrivate.cancelOrder(accountOrder.exchangeOrderId, accountOrder.tradeContext));
  } catch (const std::exception& e) {
    log::error("Unable to cancel order '{}' on {}: {}", accountOrder.exchangeOrderId, exchangePrivate.exchangeName(),
               e.what());
  }
}

void AccountsOrderExecutor::updateAccountOrder(AccountOrder& accountOrder, const api::OrderInfo& orderInfo) {
  Account& account = _accounts[accountOrder.accountPos];
  const TradeSide tradeSide = accountOrder.tradeContext.side;

  // Amounts of an order info are the total of the order, only add the part which is not yet known
  AvailableToAmount(account, tradeSide) += orderInfo.tradedAmounts.to - accountOrder.orderInfo.tradedAmounts.to;
  if (orderInfo.isClosed) {
    AvailableFromAmount(account, tradeSide) += accountOrder.from - orderInfo.tradedAmounts.from;
  }

  accountOrder.orderInfo = orderInfo;
}

OrderId AccountsOrderExecutor::findUnknownOrder(const AccountOrder& accountOrder) {
  const Duration maxAge = (Clock::now() - accountOrder.placedTime) + kMaxClockDifference;
  const OrdersConstraints ordersConstraints(_market.base(), _market.quote(), kUndefinedDuration, maxAge);

  const bool isMarketOrder = accountOrder.price == 0;

  // The user may have other orders on this market. All criteria are checked, even the ones given in the constraints as
  // some exchanges do not apply all of them.
  const auto isSameOrder = [&](const auto& order) {
    return order.side() == accountOrder.tradeContext.side && !_exchangeOrderIds.contains(order.id()) &&
           order.placedTime() >= accountOrder.placedTime - kMaxClockDifference &&
           IsVolumeConsistent(order, accountOrder.volume, isMarketOrder) &&
           (isMarketOrder || std::abs(Ratio(order.price(), accountOrder.price) - 1) <= kMaxPriceRatioDifference);
  };

  const auto findOrderId = [&isSameOrder](const auto& orders) {
    const auto orderIt = std::ranges::find_if(orders, isSameOrder);
    return orderIt == orders.end() ? OrderId() : orderIt->id();
  };

  api::ExchangePrivate& exchangePrivate = *_accounts[accountOrder.accountPos].pExchangePrivate;

  OrderId orderId = findOrderId(exchangePrivate.queryOpenedOrders(ordersConstraints));
  if (orderId.empty()) {
    // It may have been immediately matched
    orderId = findOrderId(exchangePrivate.queryClosedOrders(ordersConstraints));
  }
  if (!orderId.empty()) {
    log::warn("Found order '{}' on {} whose placement query failed", orderId, exchangePrivate.exchangeName());
  }
  return orderId;
}

api::OrderInfo AccountsOrderExecutor::aggregate(AccountOrderVectorMap::iterator orderIt) {
  api::OrderInfo ret;
  ret.isClosed = true;
  for (const AccountOrder& accountOrder : orderIt->second) {
    ret.tradedAmounts += accountOrder.orderInfo.tradedAmounts;
    ret.isClosed = ret.isClosed && accountOrder.orderInfo.isClosed;
  }
  if (ret.isClosed) {
    _openedOrders.erase(orderIt);
  }
  return ret;
}

AccountsOrderExecutor::AccountVector ReserveStartAmounts(ExchangeNameSpan accountNames, MonetaryAmount startBaseAmount,
                                                         MonetaryAmount startQuoteAmount,
                                                         BalancePerExchange& balancePerExchange) {
  struct AccountBalance {
    AccountsOrderExecutor::Account account;
    BalancePortfolio* pBalance;
  };

  SmallVector<AccountBalance, kTypicalNbPrivateAccounts> accountBalances;
  for (const ExchangeName& accountName : accountNames) {
    const auto balanceIt = std::ranges::find_if(balancePerExchange, [&accountName](const auto& exchangeBalance) {
      return exchangeBalance.first->matches(accountName);
    });
    if (balanceIt == balancePerExchange.end()) {
      throw invalid_argument("Unable to place real orders on {}, no balance found", accountName);
    }
    accountBalances.push_back(
        AccountBalance{AccountsOrderExecutor::Account{&balanceIt->first->apiPrivate(),
                                                      MonetaryAmount(0, startBaseAmount.currencyCode()),
                                                      MonetaryAmount(0, startQuoteAmount.currencyCode())},
                       &balanceIt->second});
  }

  const auto reserve = [&accountBalances](MonetaryAmount startAmount, auto pAccountAmount) {
    const CurrencyCode currencyCode = startAmount.currencyCode();
    const MonetaryAmount missingAmount = SplitAmount(
        startAmount, accountBalances,
        [currencyCode](const AccountBalance& accountBalance) { return accountBalance.pBalance->get(currencyCode); },
        [pAccountAmount](AccountBalance& accountBalance, MonetaryAmount amount) {
          accountBalance.account.*pAccountAmount += amount;
          *accountBalance.pBalance += -amount;
        });
    if (missingAmount > 0) {
      throw invalid_argument("Unable to start with {}, {} missing on the accounts", startAmount, missingAmount);
    }
  };

  reserve(startBaseAmount, &AccountsOrderExecutor::Account::availableBaseAmount);
  reserve(startQuoteAmount, &AccountsOrderExecutor::Account::availableQuoteAmount);

  AccountsOrderExecutor::AccountVector accounts;
  for (const AccountBalance& accountBalance : accountBalances) {
    accounts.push_back(accountBalance.account);
  }
  return accounts;
}

}  // namespace cct
