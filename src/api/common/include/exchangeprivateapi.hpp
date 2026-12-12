#pragma once

#include <exception>
#include <span>
#include <string_view>
#include <thread>
#include <utility>

#include "apikey.hpp"
#include "balanceoptions.hpp"
#include "balanceportfolio.hpp"
#include "cache-file-updator-interface.hpp"
#include "cachedresultvault.hpp"
#include "cct_exception.hpp"
#include "cct_log.hpp"
#include "currencycode.hpp"
#include "currencyexchangeflatset.hpp"
#include "depositsconstraints.hpp"
#include "exchangeprivateapitypes.hpp"
#include "exchangepublicapi.hpp"
#include "exchangepublicapitypes.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "monetaryamountbycurrencyset.hpp"
#include "orderid.hpp"
#include "ordersconstraints.hpp"
#include "permanentrequestoptions.hpp"
#include "timedef.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"
#include "wallet.hpp"
#include "withdrawinfo.hpp"
#include "withdrawsconstraints.hpp"

namespace cct {

class CoincenterInfo;
class TradeOptions;
class WithdrawOptions;

namespace api {
class ExchangePrivate : public CacheFileUpdatorInterface {
 public:
  virtual ~ExchangePrivate() = default;

  std::string_view keyName() const { return _apiKey.name(); }

  /// Returns true if that API key looks valid.
  /// Note that this method is not expected to detect all limitations of the API Key (IP, query type) that are defined
  /// by the platform. It is designed to catch easy invalidations only.
  virtual bool validateApiKey() = 0;

  /// Retrieve the possible currencies known by current exchange.
  /// Information should be fully set with private key.
  virtual CurrencyExchangeFlatSet queryTradableCurrencies() = 0;

  /// Get a fast overview of the account balance on this exchange.
  BalancePortfolio getAccountBalance(const BalanceOptions& balanceOptions = BalanceOptions());

  /// Get the deposit wallet of given currency associated to this exchange.
  virtual Wallet queryDepositWallet(CurrencyCode currencyCode) = 0;

  /// Tells whether this API has the capability to generate deposit address.
  /// If not, user should first create manually the deposit address on the website of the exchange.
  virtual bool canGenerateDepositAddress() const = 0;

  /// Get closed (without any remaining unmatched amount) orders filtered according to given constraints
  /// Depending on the exchange API, it's not always possible to retrieve them all easily matching the constraints,
  /// try to specify the market to increase your chances of having a successful query.
  virtual ClosedOrderVector queryClosedOrders(
      const OrdersConstraints& closedOrdersConstraints = OrdersConstraints()) = 0;

  /// Get opened orders filtered according to given constraints
  virtual OpenedOrderVector queryOpenedOrders(
      const OrdersConstraints& openedOrdersConstraints = OrdersConstraints()) = 0;

  /// Cancel all opened orders on the exchange that matches given constraints
  /// @return number of opened orders cancelled
  virtual int cancelOpenedOrders(const OrdersConstraints& openedOrdersConstraints = OrdersConstraints()) = 0;

  /// Get recent deposits filtered according to given constraints
  virtual DepositsSet queryRecentDeposits(const DepositsConstraints& depositsConstraints = DepositsConstraints()) = 0;

  /// Get recent withdraws filtered according to given constraints
  virtual WithdrawsSet queryRecentWithdraws(
      const WithdrawsConstraints& withdrawsConstraints = WithdrawsConstraints()) = 0;

  /// Convert given amount on one market determined by the currencies of start amount and the destination one.
  /// Returned MonetaryAmount is a net amount (fees deduced) in the other currency.
  /// This function is necessarily a blocking call (synchronous) as it returns the converted amount.
  /// Because of this, it needs to expire at some point (and thus returning a non fully converted amount, or even 0
  /// if nothing was traded).
  /// @param from the starting amount from which conversion will be done
  /// @param toCurrency the destination currency
  /// @return trade amounts (fees deduced)
  TradedAmounts trade(MonetaryAmount from, CurrencyCode toCurrency, const TradeOptions& options) {
    return trade(from, toCurrency, options, _exchangePublic.findMarketsPath(from.currencyCode(), toCurrency));
  }

  /// Variation of 'trade' with already computed conversion path
  TradedAmounts trade(MonetaryAmount from, CurrencyCode toCurrency, const TradeOptions& options,
                      const MarketsPath& conversionPath);

  /// Withdraws an amount from 'this' exchange to 'targetExchange'.
  /// This method is synchronous:
  ///   - It first waits that withdrawal has been successfully sent from 'this'
  ///   - It then waits that deposit has arrived to 'targetExchange'
  /// @param grossAmount gross amount to withdraw, including the fee that will be deduced.
  /// @param targetExchange private exchange to which we should deliver the transfer
  /// @param withdrawOptions specific options for this withdraw
  /// @return information about the withdraw
  DeliveredWithdrawInfo withdraw(MonetaryAmount grossAmount, ExchangePrivate& targetExchange,
                                 const WithdrawOptions& withdrawOptions);

  /// Retrieve the fixed withdrawal fees per currency.
  /// Some exchanges provide this service in the public REST API but not all, hence this private API flavor.
  virtual MonetaryAmountByCurrencySet queryWithdrawalFees() { return _exchangePublic.queryWithdrawalFees(); }

  /// Retrieve the withdrawal fee of a Currency only
  /// Some exchanges provide this service in the public REST API but not all, hence this private API flavor.
  virtual std::optional<MonetaryAmount> queryWithdrawalFee(CurrencyCode currencyCode) {
    return _exchangePublic.queryWithdrawalFee(currencyCode);
  }

  /// Attempts to clean small remaining amount on 'currencyCode' of this exchange.
  /// Returns the amounts actually traded with the final amount balance on this currency
  TradedAmountsVectorWithFinalAmount queryDustSweeper(CurrencyCode currencyCode);

  /// Place an order in mode fire and forget.
  /// When this method ends, order should be successfully placed in the exchange, or if not possible (for instance, too
  /// small volume) return a closed PlaceOrderInfo.
  /// An exception is thrown if the query fails: the order may have been placed nevertheless.
  /// This method will not be called in simulation mode if the exchange does not support it (ie: when
  /// isSimulatedOrderSupported == false)
  /// @param from the remaining from amount to trade
  virtual PlaceOrderInfo placeOrder(MonetaryAmount from, MonetaryAmount volume, MonetaryAmount price,
                                    const TradeInfo& tradeInfo) = 0;

  /// Cancel given order id and return its possible matched amounts.
  /// When this methods ends, order should be successfully cancelled and its matched parts returned definitely (trade
  /// automaton will not come back on this order later on)
  /// An exception is thrown if the status of the order is unknown.
  virtual OrderInfo cancelOrder(OrderIdView orderId, const TradeContext& tradeContext) = 0;

  /// Query an order and return and 'OrderInfo' with its matched parts and if it is closed or not (closed means that its
  /// status and matched parts will not evolve in the future).
  /// An exception is thrown if the status of the order is unknown, it should never be returned as closed in this case.
  virtual OrderInfo queryOrderInfo(OrderIdView orderId, const TradeContext& tradeContext) = 0;

  /// Builds an ExchangeName wrapping the exchange and the key name
  ExchangeName exchangeName() const { return ExchangeName(_exchangePublic.exchangeNameEnum(), _apiKey.name()); }

  const auto& exchangeConfig() const { return _exchangePublic.exchangeConfig(); }

 protected:
  ExchangePrivate(const CoincenterInfo& coincenterInfo, ExchangePublic& exchangePublic, const APIKey& apiKey);

  virtual BalancePortfolio queryAccountBalance(const BalanceOptions& balanceOptions = BalanceOptions()) = 0;

  /// Return true if exchange supports simulated order (some exchanges such as Kraken or Binance for instance
  /// support this query parameter)
  virtual bool isSimulatedOrderSupported() const = 0;

  /// Returns the status of an order that has just been placed, given by 'queryStatus'.
  /// If it throws, the order is returned as opened without any matched amount, so that its id is not lost by the
  /// caller.
  template <class QueryStatusFunc>
  static OrderInfo QueryPlacedOrderInfo(const TradeContext& tradeContext, OrderIdView orderId,
                                        QueryStatusFunc queryStatus) {
    try {
      return queryStatus();
    } catch (const std::exception& e) {
      log::error("Order '{}' has been placed on {}, but its status is unknown: {}", orderId, tradeContext.market,
                 e.what());
    }
    return OrderInfo{TradedAmounts(tradeContext.fromCur(), tradeContext.toCur())};
  }

  /// Returns the final status of an order whose cancel has been requested, given by 'queryStatus'.
  /// Some exchanges only register the request and cancel the order a bit later: its status is queried several times if
  /// needed, for less than 2 seconds in total with the default delay (plus the time of the queries).
  /// An exception is thrown if the order is still opened after that, or if a query fails.
  template <class QueryStatusFunc>
  static OrderInfo QueryCancelledOrderInfo(OrderIdView orderId, QueryStatusFunc queryStatus,
                                           Duration retryDelay = milliseconds(50)) {
    static constexpr int kNbMaxQueries = 6;
    for (int queryPos = 0; queryPos < kNbMaxQueries; ++queryPos) {
      if (queryPos != 0) {
        std::this_thread::sleep_for(retryDelay);
        retryDelay *= 2;
      }
      const OrderInfo orderInfo = queryStatus();
      if (orderInfo.isClosed) {
        return orderInfo;
      }
    }
    throw exception("Order '{}' is still opened after its cancel", orderId);
  }

  /// Orders a withdraw in mode fire and forget.
  virtual InitiatedWithdrawInfo launchWithdraw(MonetaryAmount grossAmount, Wallet&& destinationWallet) = 0;

  /// Check if withdraw has been received by 'this' exchange.
  /// If so, return a non-default MonetaryAmount with the net received amount
  virtual ReceivedWithdrawInfo queryWithdrawDelivery(const InitiatedWithdrawInfo& initiatedWithdrawInfo,
                                                     const SentWithdrawInfo& sentWithdrawInfo);

  /// Trades on a single market. If a query fails the trade is interrupted, and what has been traded so far is returned.
  TradedAmounts marketTrade(MonetaryAmount from, const TradeOptions& tradeOptions, Market mk);

  void marketTradeProcess(MonetaryAmount from, const TradeOptions& tradeOptions, Market mk,
                          TradedAmounts& totalTradedAmounts);

  PermanentRequestOptions::Builder permanentHttpRequestOptionsBuilder() const;

  ExchangePublic& _exchangePublic;
  CachedResultVault& _cachedResultVault{_exchangePublic._cachedResultVault};
  const CoincenterInfo& _coincenterInfo;
  const APIKey& _apiKey;

 private:
  PlaceOrderInfo placeOrderProcess(MonetaryAmount& from, MonetaryAmount price, const TradeInfo& tradeInfo);

  PlaceOrderInfo computeSimulatedMatchedPlacedOrderInfo(MonetaryAmount volume, MonetaryAmount price,
                                                        const TradeInfo& tradeInfo) const;

  std::pair<TradedAmounts, Market> isSellingPossibleOneShotDustSweeper(std::span<const Market> possibleMarkets,
                                                                       MonetaryAmount amountBalance,
                                                                       const TradeOptions& tradeOptions);

  TradedAmounts buySomeAmountToMakeFutureSellPossible(std::span<const Market> possibleMarkets,
                                                      MarketPriceMap& marketPriceMap, MonetaryAmount dustThreshold,
                                                      const BalancePortfolio& balance, const TradeOptions& tradeOptions,
                                                      const MonetaryAmountByCurrencySet& dustThresholds);

  /// Check if withdraw has been confirmed and successful from 'this' exchange
  SentWithdrawInfo isWithdrawSuccessfullySent(const InitiatedWithdrawInfo& initiatedWithdrawInfo);

  void computeEquiCurrencyAmounts(BalancePortfolio& balancePortfolio, CurrencyCode equiCurrency);
};
}  // namespace api
}  // namespace cct
