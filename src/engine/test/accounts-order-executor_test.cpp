#include "accounts-order-executor.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <string_view>

#include "balanceportfolio.hpp"
#include "cct_exception.hpp"
#include "cct_invalid_argument_exception.hpp"
#include "closed-order.hpp"
#include "exchange-name-enum.hpp"
#include "exchange-names.hpp"
#include "exchange.hpp"
#include "exchangedata_test.hpp"
#include "exchangeprivateapi_mock.hpp"
#include "exchangeprivateapitypes.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "opened-order.hpp"
#include "orderid.hpp"
#include "ordersconstraints.hpp"
#include "priceoptionsdef.hpp"
#include "queryresulttypes.hpp"
#include "timedef.hpp"
#include "tradedamounts.hpp"
#include "tradedefinitions.hpp"
#include "tradeinfo.hpp"
#include "tradeside.hpp"

namespace cct {

using ::testing::_;
using ::testing::Return;
using ::testing::Throw;
using ::testing::Truly;

namespace {
constexpr std::string_view kId = "1";

api::PlaceOrderInfo MakePlacedOrder(std::string_view exchangeOrderId, MonetaryAmount tradedFrom,
                                    MonetaryAmount tradedTo, bool isClosed = false) {
  return {api::OrderInfo{TradedAmounts(tradedFrom, tradedTo), isClosed}, OrderId(exchangeOrderId)};
}

api::OrderInfo MakeOrderInfo(std::string_view tradedFrom, std::string_view tradedTo, bool isClosed = false) {
  return {TradedAmounts(MonetaryAmount(tradedFrom), MonetaryAmount(tradedTo)), isClosed};
}
}  // namespace

class AccountsOrderExecutorTest : public ExchangesBaseTest {
 protected:
  using Account = AccountsOrderExecutor::Account;

  // Both accounts are on the same exchange. The second one has more EUR, the first one has more ETH.
  [[nodiscard]] AccountsOrderExecutor createExecutor(Duration unknownOrderDelay = std::chrono::hours(1)) {
    return {market,
            {Account{&account1, MonetaryAmount("3ETH"), MonetaryAmount("100EUR")},
             Account{&account2, MonetaryAmount("1ETH"), MonetaryAmount("400EUR")}},
            unknownOrderDelay};
  }

  Market market{"ETH", "EUR"};
  MonetaryAmount price{"100EUR"};
  MonetaryAmount zeroBase{0, "ETH"};
  MonetaryAmount zeroQuote{0, "EUR"};
  api::MockExchangePrivate& account1{ExchangePrivate(exchange3)};
  api::MockExchangePrivate& account2{ExchangePrivate(exchange4)};
};

TEST_F(AccountsOrderExecutorTest, AvailableAmountsAreTheSumOfAccounts) {
  const AccountsOrderExecutor executor = createExecutor();

  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("4ETH"));
  EXPECT_EQ(executor.availableQuoteAmount(), MonetaryAmount("500EUR"));
}

TEST_F(AccountsOrderExecutorTest, OrderIsPlacedInRealModeOnLargestAccountOnly) {
  const auto isExpectedTradeInfo = [this](const api::TradeInfo& tradeInfo) {
    return tradeInfo.tradeContext.market == market && tradeInfo.tradeContext.side == TradeSide::buy &&
           tradeInfo.options.tradeMode() == TradeMode::real && !tradeInfo.options.isTakerStrategy(false);
  };

  EXPECT_CALL(account1, placeOrder(_, _, _, _)).Times(0);
  EXPECT_CALL(account2, placeOrder(MonetaryAmount("300EUR"), MonetaryAmount("3ETH"), price, Truly(isExpectedTradeInfo)))
      .WillOnce(Return(MakePlacedOrder("exchange-id", zeroQuote, zeroBase)));

  AccountsOrderExecutor executor = createExecutor();

  const api::OrderInfo orderInfo =
      executor.placeOrder(kId, TradeSide::buy, MonetaryAmount("300EUR"), price, PriceStrategy::maker);

  EXPECT_FALSE(orderInfo.isClosed);
  EXPECT_EQ(orderInfo.tradedAmounts.from, 0);

  // The amount of the opened order cannot be used anymore
  EXPECT_EQ(executor.availableQuoteAmount(), MonetaryAmount("200EUR"));
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("4ETH"));
}

TEST_F(AccountsOrderExecutorTest, OnlyTakerIsPlacedAtMarketPrice) {
  for (const PriceStrategy priceStrategy : {PriceStrategy::maker, PriceStrategy::nibble, PriceStrategy::taker}) {
    const bool isTakerExpected = priceStrategy == PriceStrategy::taker;
    EXPECT_CALL(account1, placeOrder(_, _, _, Truly([isTakerExpected](const api::TradeInfo& tradeInfo) {
                                       return tradeInfo.options.isTakerStrategy(false) == isTakerExpected;
                                     })))
        .WillOnce(Return(MakePlacedOrder("exchange-id", MonetaryAmount("1ETH"), MonetaryAmount("100EUR"), true)));

    AccountsOrderExecutor executor = createExecutor();
    EXPECT_TRUE(executor.placeOrder(kId, TradeSide::sell, MonetaryAmount("1ETH"), price, priceStrategy).isClosed);
  }
}

TEST_F(AccountsOrderExecutorTest, OrderIsSplitBetweenAccounts) {
  EXPECT_CALL(account2, placeOrder(MonetaryAmount("400EUR"), MonetaryAmount("4ETH"), price, _))
      .WillOnce(Return(MakePlacedOrder("id2", MonetaryAmount("400EUR"), MonetaryAmount("3.99ETH"), true)));
  EXPECT_CALL(account1, placeOrder(MonetaryAmount("50EUR"), MonetaryAmount("0.5ETH"), price, _))
      .WillOnce(Return(MakePlacedOrder("id1", zeroQuote, zeroBase)));

  AccountsOrderExecutor executor = createExecutor();

  api::OrderInfo orderInfo =
      executor.placeOrder(kId, TradeSide::buy, MonetaryAmount("450EUR"), price, PriceStrategy::maker);

  // The order is still opened if at least one of its parts is
  EXPECT_EQ(orderInfo, MakeOrderInfo("400EUR", "3.99ETH"));
  EXPECT_EQ(executor.availableQuoteAmount(), MonetaryAmount("50EUR"));
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("7.99ETH"));

  // Closed part should not be queried again
  EXPECT_CALL(account2, queryOrderInfo(_, _)).Times(0);
  EXPECT_CALL(account1, queryOrderInfo(std::string_view("id1"), _))
      .WillOnce(Return(MakeOrderInfo("50EUR", "0.5ETH", true)));

  orderInfo = executor.queryOrder(kId);

  EXPECT_EQ(orderInfo, MakeOrderInfo("450EUR", "4.49ETH", true));
  EXPECT_EQ(executor.availableQuoteAmount(), MonetaryAmount("50EUR"));
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("8.49ETH"));
}

// The exchanges return all the traded amounts since the placement of the order, they should not be counted twice.
TEST_F(AccountsOrderExecutorTest, PartialMatchesAreCountedOnce) {
  EXPECT_CALL(account1, placeOrder(MonetaryAmount("2ETH"), MonetaryAmount("2ETH"), price, _))
      .WillOnce(Return(MakePlacedOrder("id1", MonetaryAmount("0.5ETH"), MonetaryAmount("49EUR"))));
  EXPECT_CALL(account1, queryOrderInfo(std::string_view("id1"), _))
      .WillOnce(Return(MakeOrderInfo("0.5ETH", "49EUR")))
      .WillOnce(Return(MakeOrderInfo("1.5ETH", "147EUR")));
  EXPECT_CALL(account1, cancelOrder(std::string_view("id1"), _))
      .WillOnce(Return(MakeOrderInfo("1.6ETH", "156.8EUR", true)));

  AccountsOrderExecutor executor = createExecutor();

  executor.placeOrder(kId, TradeSide::sell, MonetaryAmount("2ETH"), price, PriceStrategy::maker);
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("2ETH"));
  EXPECT_EQ(executor.availableQuoteAmount(), MonetaryAmount("549EUR"));

  EXPECT_EQ(executor.queryOrder(kId), MakeOrderInfo("0.5ETH", "49EUR"));
  EXPECT_EQ(executor.availableQuoteAmount(), MonetaryAmount("549EUR"));

  EXPECT_EQ(executor.queryOrder(kId), MakeOrderInfo("1.5ETH", "147EUR"));
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("2ETH"));
  EXPECT_EQ(executor.availableQuoteAmount(), MonetaryAmount("647EUR"));

  // The amount which is not matched is available again once the order is cancelled
  EXPECT_EQ(executor.cancelOrder(kId), MakeOrderInfo("1.6ETH", "156.8EUR", true));
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("2.4ETH"));
  EXPECT_EQ(executor.availableQuoteAmount(), MonetaryAmount("656.8EUR"));

  // The closed order is forgotten
  EXPECT_THROW(executor.queryOrder(kId), exception);
  EXPECT_THROW(executor.cancelOrder(kId), exception);
}

TEST_F(AccountsOrderExecutorTest, RejectedOrderReleasesItsAmount) {
  EXPECT_CALL(account1, placeOrder(_, _, _, _))
      .WillOnce(Return(MakePlacedOrder("UndefinedId", zeroBase, zeroQuote, true)));

  AccountsOrderExecutor executor = createExecutor();

  const api::OrderInfo orderInfo =
      executor.placeOrder(kId, TradeSide::sell, MonetaryAmount("0.0001ETH"), price, PriceStrategy::maker);

  EXPECT_TRUE(orderInfo.isClosed);
  EXPECT_EQ(orderInfo.tradedAmounts.from, 0);
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("4ETH"));
}

TEST_F(AccountsOrderExecutorTest, FailedQueriesKeepTheOrderOpened) {
  EXPECT_CALL(account1, placeOrder(_, _, _, _)).WillOnce(Return(MakePlacedOrder("id1", zeroBase, zeroQuote)));
  EXPECT_CALL(account1, queryOrderInfo(_, _)).WillOnce(Throw(exception("Query error")));
  EXPECT_CALL(account1, cancelOrder(_, _))
      .WillOnce(Throw(exception("Cancel error")))
      .WillOnce(Return(MakeOrderInfo("0ETH", "0EUR", true)));

  AccountsOrderExecutor executor = createExecutor();

  executor.placeOrder(kId, TradeSide::sell, MonetaryAmount("2ETH"), price, PriceStrategy::maker);

  EXPECT_FALSE(executor.queryOrder(kId).isClosed);
  EXPECT_FALSE(executor.cancelOrder(kId).isClosed);
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("2ETH"));

  EXPECT_TRUE(executor.cancelOrder(kId).isClosed);
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("4ETH"));
}

TEST_F(AccountsOrderExecutorTest, OrderIdsShouldBeUnique) {
  EXPECT_CALL(account1, placeOrder(_, _, _, _)).WillOnce(Return(MakePlacedOrder("id1", zeroBase, zeroQuote)));

  AccountsOrderExecutor executor = createExecutor();

  executor.placeOrder(kId, TradeSide::sell, MonetaryAmount("1ETH"), price, PriceStrategy::maker);
  EXPECT_THROW(executor.placeOrder(kId, TradeSide::sell, MonetaryAmount("1ETH"), price, PriceStrategy::maker),
               exception);
}

// When the placement query fails (timeout for instance), the order may have been placed nevertheless.
class AccountsOrderExecutorUnknownOrderTest : public AccountsOrderExecutorTest {
 protected:
  void placeUnknownOrder(AccountsOrderExecutor& executor) {
    EXPECT_CALL(account1, placeOrder(_, _, _, _)).WillOnce(Throw(exception("Timeout")));

    const api::OrderInfo orderInfo =
        executor.placeOrder(kId, TradeSide::sell, MonetaryAmount("2ETH"), price, PriceStrategy::maker);

    EXPECT_FALSE(orderInfo.isClosed);
    EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("2ETH"));
  }

  [[nodiscard]] OpenedOrder makeOpenedOrder(std::string_view orderId, TradeSide tradeSide) const {
    return {OrderId(orderId), zeroBase, MonetaryAmount("2ETH"), price, Clock::now(), tradeSide};
  }
};

TEST_F(AccountsOrderExecutorUnknownOrderTest, FoundInOpenedOrders) {
  AccountsOrderExecutor executor = createExecutor();
  placeUnknownOrder(executor);

  const auto isRecentMarketOrders = [this](const OrdersConstraints& ordersConstraints) {
    return ordersConstraints.market() == market && ordersConstraints.isPlacedTimeAfterDefined() &&
           ordersConstraints.placedAfter() > Clock::now() - std::chrono::minutes(1);
  };

  // An order of the opposite side is not ours
  EXPECT_CALL(account1, queryOpenedOrders(Truly(isRecentMarketOrders)))
      .WillOnce(
          Return(OpenedOrderVector{makeOpenedOrder("other", TradeSide::buy), makeOpenedOrder("id1", TradeSide::sell)}));
  EXPECT_CALL(account1, queryClosedOrders(_)).Times(0);
  EXPECT_CALL(account1, queryOrderInfo(std::string_view("id1"), _))
      .WillOnce(Return(MakeOrderInfo("1ETH", "100EUR")))
      .WillOnce(Return(MakeOrderInfo("2ETH", "200EUR", true)));

  EXPECT_EQ(executor.queryOrder(kId), MakeOrderInfo("1ETH", "100EUR"));
  EXPECT_EQ(executor.queryOrder(kId), MakeOrderInfo("2ETH", "200EUR", true));

  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("2ETH"));
  EXPECT_EQ(executor.availableQuoteAmount(), MonetaryAmount("700EUR"));
}

TEST_F(AccountsOrderExecutorUnknownOrderTest, FoundInClosedOrdersThenCancelIsUseless) {
  AccountsOrderExecutor executor = createExecutor();
  placeUnknownOrder(executor);

  EXPECT_CALL(account1, queryOpenedOrders(_)).WillOnce(Return(OpenedOrderVector{}));
  EXPECT_CALL(account1, queryClosedOrders(_))
      .WillOnce(Return(ClosedOrderVector{
          ClosedOrder("id1", MonetaryAmount("2ETH"), price, Clock::now(), Clock::now(), TradeSide::sell)}));
  EXPECT_CALL(account1, queryOrderInfo(std::string_view("id1"), _))
      .WillOnce(Return(MakeOrderInfo("2ETH", "199EUR", true)));
  EXPECT_CALL(account1, cancelOrder(_, _)).Times(0);

  EXPECT_EQ(executor.cancelOrder(kId), MakeOrderInfo("2ETH", "199EUR", true));
}

TEST_F(AccountsOrderExecutorUnknownOrderTest, ReleasedOnlyAfterDelay) {
  AccountsOrderExecutor executorLongDelay = createExecutor();
  placeUnknownOrder(executorLongDelay);

  EXPECT_CALL(account1, queryOpenedOrders(_)).WillRepeatedly(Return(OpenedOrderVector{}));
  EXPECT_CALL(account1, queryClosedOrders(_)).WillRepeatedly(Return(ClosedOrderVector{}));
  EXPECT_CALL(account1, cancelOrder(_, _)).Times(0);

  EXPECT_FALSE(executorLongDelay.queryOrder(kId).isClosed);
  EXPECT_FALSE(executorLongDelay.cancelOrder(kId).isClosed);
  EXPECT_EQ(executorLongDelay.availableBaseAmount(), MonetaryAmount("2ETH"));

  AccountsOrderExecutor executorNoDelay = createExecutor(Duration{});
  placeUnknownOrder(executorNoDelay);

  EXPECT_TRUE(executorNoDelay.queryOrder(kId).isClosed);
  EXPECT_EQ(executorNoDelay.availableBaseAmount(), MonetaryAmount("4ETH"));
}

// The amount should not be released if we are not even able to look for the order
TEST_F(AccountsOrderExecutorUnknownOrderTest, NotReleasedIfOrdersCannotBeQueried) {
  AccountsOrderExecutor executor = createExecutor(Duration{});
  placeUnknownOrder(executor);

  EXPECT_CALL(account1, queryOpenedOrders(_)).WillOnce(Throw(exception("Timeout")));

  EXPECT_FALSE(executor.queryOrder(kId).isClosed);
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("2ETH"));
}

TEST_F(AccountsOrderExecutorUnknownOrderTest, KnownOrderIsNotMistakenForTheUnknownOne) {
  AccountsOrderExecutor executor = createExecutor(Duration{});

  EXPECT_CALL(account1, placeOrder(_, _, _, _))
      .WillOnce(Return(MakePlacedOrder("id1", zeroBase, zeroQuote)))
      .WillOnce(Return(MakePlacedOrder("UndefinedId", zeroBase, zeroQuote)));

  executor.placeOrder("1", TradeSide::sell, MonetaryAmount("1ETH"), price, PriceStrategy::maker);
  EXPECT_FALSE(executor.placeOrder("2", TradeSide::sell, MonetaryAmount("1ETH"), price, PriceStrategy::maker).isClosed);

  EXPECT_CALL(account1, queryOpenedOrders(_))
      .WillOnce(Return(OpenedOrderVector{makeOpenedOrder("id1", TradeSide::sell)}));
  EXPECT_CALL(account1, queryClosedOrders(_)).WillOnce(Return(ClosedOrderVector{}));
  EXPECT_CALL(account1, queryOrderInfo(_, _)).Times(0);

  EXPECT_TRUE(executor.queryOrder("2").isClosed);
}

// Adopting an order of the user would count its traded amounts, or even cancel it
TEST_F(AccountsOrderExecutorUnknownOrderTest, OrdersOfTheUserAreNotMistakenForTheUnknownOne) {
  AccountsOrderExecutor executor = createExecutor(Duration{});
  placeUnknownOrder(executor);

  const TimePoint now = Clock::now();
  const TimePoint oldTime = now - std::chrono::hours(3);
  const MonetaryAmount volume("2ETH");

  EXPECT_CALL(account1, queryOpenedOrders(_))
      .WillOnce(Return(
          OpenedOrderVector{OpenedOrder("old", zeroBase, volume, price, oldTime, TradeSide::sell),
                            OpenedOrder("large", zeroBase, MonetaryAmount("2.5ETH"), price, now, TradeSide::sell),
                            OpenedOrder("small", zeroBase, MonetaryAmount("0.5ETH"), price, now, TradeSide::sell),
                            OpenedOrder("price", zeroBase, volume, MonetaryAmount("120EUR"), now, TradeSide::sell)}));
  EXPECT_CALL(account1, queryClosedOrders(_))
      .WillOnce(
          Return(ClosedOrderVector{ClosedOrder("old", volume, price, oldTime, oldTime, TradeSide::sell),
                                   ClosedOrder("large", MonetaryAmount("2.5ETH"), price, now, now, TradeSide::sell),
                                   ClosedOrder("cancelled", zeroBase, price, now, now, TradeSide::sell),
                                   ClosedOrder("price", volume, MonetaryAmount("80EUR"), now, now, TradeSide::sell)}));
  EXPECT_CALL(account1, queryOrderInfo(_, _)).Times(0);
  EXPECT_CALL(account1, cancelOrder(_, _)).Times(0);

  EXPECT_TRUE(executor.queryOrder(kId).isClosed);
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("4ETH"));
}

// The exchange may truncate the volume and round the price
TEST_F(AccountsOrderExecutorUnknownOrderTest, FoundWithAdjustedVolumeAndPrice) {
  AccountsOrderExecutor executor = createExecutor(Duration{});
  placeUnknownOrder(executor);

  EXPECT_CALL(account1, queryOpenedOrders(_))
      .WillOnce(Return(OpenedOrderVector{OpenedOrder("id1", zeroBase, MonetaryAmount("1.9ETH"),
                                                     MonetaryAmount("101EUR"), Clock::now(), TradeSide::sell)}));
  EXPECT_CALL(account1, queryOrderInfo(std::string_view("id1"), _)).WillOnce(Return(MakeOrderInfo("0ETH", "0EUR")));

  EXPECT_FALSE(executor.queryOrder(kId).isClosed);
}

// Some exchanges do not return any price for market orders
TEST_F(AccountsOrderExecutorUnknownOrderTest, MarketOrderFoundWithoutPrice) {
  AccountsOrderExecutor executor = createExecutor(Duration{});

  EXPECT_CALL(account1, placeOrder(_, _, _, _)).WillOnce(Throw(exception("Timeout")));
  executor.placeOrder(kId, TradeSide::sell, MonetaryAmount("2ETH"), price, PriceStrategy::taker);

  EXPECT_CALL(account1, queryOpenedOrders(_)).WillOnce(Return(OpenedOrderVector{}));
  EXPECT_CALL(account1, queryClosedOrders(_))
      .WillOnce(Return(ClosedOrderVector{
          ClosedOrder("id1", MonetaryAmount("2ETH"), zeroQuote, Clock::now(), Clock::now(), TradeSide::sell)}));
  EXPECT_CALL(account1, queryOrderInfo(std::string_view("id1"), _))
      .WillOnce(Return(MakeOrderInfo("2ETH", "199EUR", true)));

  EXPECT_EQ(executor.queryOrder(kId), MakeOrderInfo("2ETH", "199EUR", true));
  EXPECT_EQ(executor.availableBaseAmount(), MonetaryAmount("2ETH"));
}

class ReserveStartAmountsTest : public ExchangesBaseTest {
 protected:
  ExchangeName user1{ExchangeNameEnum::huobi, "testuser1"};
  ExchangeName user2{ExchangeNameEnum::huobi, "testuser2"};
  ExchangeNames accountNames{user1, user2};
  BalancePerExchange balancePerExchange{
      {&exchange3, BalancePortfolio{MonetaryAmount("3ETH"), MonetaryAmount("100EUR")}},
      {&exchange4, BalancePortfolio{MonetaryAmount("1ETH"), MonetaryAmount("400EUR")}}};
};

TEST_F(ReserveStartAmountsTest, LargestAccountsFirst) {
  const AccountsOrderExecutor::AccountVector accounts =
      ReserveStartAmounts(accountNames, MonetaryAmount("2ETH"), MonetaryAmount("450EUR"), balancePerExchange);

  ASSERT_EQ(accounts.size(), 2U);

  EXPECT_EQ(accounts[0].pExchangePrivate, &exchange3.apiPrivate());
  EXPECT_EQ(accounts[0].availableBaseAmount, MonetaryAmount("2ETH"));
  EXPECT_EQ(accounts[0].availableQuoteAmount, MonetaryAmount("50EUR"));

  EXPECT_EQ(accounts[1].pExchangePrivate, &exchange4.apiPrivate());
  EXPECT_EQ(accounts[1].availableBaseAmount, MonetaryAmount(0, "ETH"));
  EXPECT_EQ(accounts[1].availableQuoteAmount, MonetaryAmount("400EUR"));
}

// The same amount should not be traded by two markets
TEST_F(ReserveStartAmountsTest, ReservedAmountsAreNotAvailableForOtherMarkets) {
  (void)ReserveStartAmounts(accountNames, MonetaryAmount("2ETH"), MonetaryAmount("450EUR"), balancePerExchange);

  EXPECT_THROW(
      (void)ReserveStartAmounts(accountNames, MonetaryAmount("1BTC"), MonetaryAmount("50EUR"), balancePerExchange),
      invalid_argument);
  EXPECT_THROW(
      (void)ReserveStartAmounts(accountNames, MonetaryAmount("0BTC"), MonetaryAmount("50.01EUR"), balancePerExchange),
      invalid_argument);
}

TEST_F(ReserveStartAmountsTest, AllRemainingAmountCanBeReserved) {
  (void)ReserveStartAmounts(accountNames, MonetaryAmount("2ETH"), MonetaryAmount("450EUR"), balancePerExchange);

  const AccountsOrderExecutor::AccountVector accounts =
      ReserveStartAmounts(accountNames, MonetaryAmount("0BTC"), MonetaryAmount("50EUR"), balancePerExchange);

  ASSERT_EQ(accounts.size(), 2U);
  EXPECT_EQ(accounts[0].availableQuoteAmount, MonetaryAmount("50EUR"));
  EXPECT_EQ(accounts[1].availableQuoteAmount, MonetaryAmount(0, "EUR"));
}

TEST_F(ReserveStartAmountsTest, AccountWithoutBalanceThrows) {
  accountNames.emplace_back(ExchangeNameEnum::huobi, "unknown-user");

  EXPECT_THROW(
      (void)ReserveStartAmounts(accountNames, MonetaryAmount("1ETH"), MonetaryAmount("1EUR"), balancePerExchange),
      invalid_argument);
}

}  // namespace cct
