#pragma once

#include <unordered_map>
#include <unordered_set>

#include "abstract-order-executor.hpp"
#include "cct_smallvector.hpp"
#include "cct_vector.hpp"
#include "exchange-names.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "orderid.hpp"
#include "priceoptionsdef.hpp"
#include "queryresulttypes.hpp"
#include "timedef.hpp"
#include "tradeinfo.hpp"
#include "tradeside.hpp"

namespace cct {

/// Places real orders on one or several accounts of a same exchange, for a single market.
/// An order is split between the accounts if none of them has enough available amount, starting by the largest ones.
class AccountsOrderExecutor : public AbstractOrderExecutor {
 public:
  struct Account {
    api::ExchangePrivate* pExchangePrivate;
    // Amounts that this object is allowed to trade, they may be lower than the balance of the account.
    MonetaryAmount availableBaseAmount;
    MonetaryAmount availableQuoteAmount;
  };

  using AccountVector = SmallVector<Account, kTypicalNbPrivateAccounts>;

  /// @param unknownOrderDelay if an exchange query to place an order fails, we do not know if the order has been
  /// placed. Its amount is released if the order is still not found on the exchange after this time.
  AccountsOrderExecutor(Market market, AccountVector accounts, Duration unknownOrderDelay = seconds(10));

  [[nodiscard]] MonetaryAmount availableBaseAmount() const override;
  [[nodiscard]] MonetaryAmount availableQuoteAmount() const override;

  api::OrderInfo placeOrder(OrderIdView orderId, TradeSide tradeSide, MonetaryAmount from, MonetaryAmount price,
                            PriceStrategy priceStrategy) override;

  api::OrderInfo queryOrder(OrderIdView orderId) override;

  api::OrderInfo cancelOrder(OrderIdView orderId) override;

 private:
  /// Part of an order that is placed on a single account.
  struct AccountOrder {
    OrderId exchangeOrderId;  // empty if unknown, when the exchange query failed
    api::TradeContext tradeContext;
    api::OrderInfo orderInfo;  // last known status
    MonetaryAmount from;
    MonetaryAmount volume;
    MonetaryAmount price;  // 0 for a market order, as it is not known in advance
    TimePoint placedTime;
    AccountVector::size_type accountPos{};
  };

  using AccountOrderVector = vector<AccountOrder>;
  using AccountOrderVectorMap = std::unordered_map<OrderId, AccountOrderVector>;

  AccountOrder placeAccountOrder(AccountVector::size_type accountPos, TradeSide tradeSide, MonetaryAmount from,
                                 MonetaryAmount price, PriceStrategy priceStrategy);

  void queryAccountOrder(AccountOrder& accountOrder);

  void cancelAccountOrder(AccountOrder& accountOrder);

  /// Sets new order info and updates the available amounts of the account accordingly.
  void updateAccountOrder(AccountOrder& accountOrder, const api::OrderInfo& orderInfo);

  /// Attempts to find an order whose placement query failed, from its side, placed time, volume and price.
  /// @return the identifier of the order on the exchange, or an empty string if not found
  OrderId findUnknownOrder(const AccountOrder& accountOrder);

  /// Returns the status of an order from its parts, and forgets it if it is closed.
  api::OrderInfo aggregate(AccountOrderVectorMap::iterator orderIt);

  AccountVector _accounts;
  AccountOrderVectorMap _openedOrders;
  std::unordered_set<OrderId> _exchangeOrderIds;  // all orders placed by this object
  Duration _unknownOrderDelay;
  Market _market;
};

/// Reserves the start amounts of a market in the balance of given accounts, starting by the largest available amounts.
/// Reserved amounts are removed from 'balancePerExchange', so that they cannot be reserved by another market.
/// An exception is thrown if an account has no balance, or if there is not enough available amount.
AccountsOrderExecutor::AccountVector ReserveStartAmounts(ExchangeNameSpan accountNames, MonetaryAmount startBaseAmount,
                                                         MonetaryAmount startQuoteAmount,
                                                         BalancePerExchange& balancePerExchange);

}  // namespace cct
