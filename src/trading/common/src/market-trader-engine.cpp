#include "market-trader-engine.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <exception>
#include <iterator>
#include <memory>
#include <span>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>

#include "abstract-market-trader.hpp"
#include "abstract-order-executor.hpp"
#include "cct_exception.hpp"
#include "cct_log.hpp"
#include "cct_vector.hpp"
#include "closed-order.hpp"
#include "enum-string.hpp"
#include "exchange-config.hpp"
#include "exchange-name-enum.hpp"
#include "exchange-tradefees-config.hpp"
#include "market-data-view.hpp"
#include "market-order-book-vector.hpp"
#include "market-trading-result.hpp"
#include "market.hpp"
#include "marketorderbook.hpp"
#include "monetaryamount.hpp"
#include "opened-order.hpp"
#include "priceoptionsdef.hpp"
#include "public-trade-vector.hpp"
#include "publictrade.hpp"
#include "stringconv.hpp"
#include "timedef.hpp"
#include "timestring.hpp"
#include "trade-range-stats.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"
#include "trader-command.hpp"
#include "tradeside.hpp"

namespace cct {

namespace {
/// Number of successive orders without any match after which we give up to sell the bought amount. An order can be
/// rejected because its amount is too small (it's then useless to insist), but also because of a temporary issue.
constexpr int kNbMaxUnmatchedClosingOrders = 20;

/// Opened orders should really not be left on the exchange, insist if they cannot be cancelled.
constexpr int kNbMaxFinalCancelTries = 15;
constexpr std::chrono::seconds kDurationBetweenFinalCancelTries{1};
}  // namespace

MarketTraderEngine::MarketTraderEngine(const schema::ExchangeConfig& exchangeConfig, Market market,
                                       MonetaryAmount startAmountBase, MonetaryAmount startAmountQuote)
    : _startAmountBase(startAmountBase),
      _startAmountQuote(startAmountQuote),
      _exchangeConfig(exchangeConfig),
      _market(market),
      _marketTraderEngineState(startAmountBase, startAmountQuote) {
  if (startAmountBase.currencyCode() != market.base() || startAmountQuote.currencyCode() != market.quote()) {
    throw exception("Inconsistent market {} and start amounts {} & {} for MarketTraderEngine", market, startAmountBase,
                    startAmountQuote);
  }
}

void MarketTraderEngine::registerMarketTrader(std::unique_ptr<AbstractMarketTrader> marketTrader) {
  if (_marketTrader) {
    throw exception("Cannot register twice a market trader to this MarketTraderEngine");
  }
  _marketTrader.swap(marketTrader);
}

void MarketTraderEngine::startLiveMode(ExchangeNameEnum exchangeNameEnum, ProfitAndLossBounds profitAndLossBounds,
                                       std::unique_ptr<AbstractOrderExecutor> orderExecutor) {
  _exchangeNameEnum = exchangeNameEnum;
  _profitAndLossBounds = profitAndLossBounds;
  _orderExecutor = std::move(orderExecutor);
  _isLive = true;
}

namespace {

template <class VectorType>
TradeRangeResultsStats ValidateRange(VectorType& vec, TimePoint earliestPossibleTime) {
  using ObjType = std::remove_cvref_t<decltype(*std::declval<VectorType>().begin())>;

  static_assert(std::is_same_v<ObjType, MarketOrderBook> || std::is_same_v<ObjType, PublicTrade>);

  static constexpr std::string_view kObjName = std::is_same_v<ObjType, MarketOrderBook> ? "order book" : "trade";

  TradeRangeResultsStats stats;

  stats.nbSuccessful = static_cast<decltype(stats.nbSuccessful)>(vec.size());

  using std::erase_if;
  const auto nbInvalidObjects = erase_if(vec, [](const auto& obj) { return !obj.isValid(); });
  if (nbInvalidObjects != 0) {
    log::error("{} {}(s) with invalid data detected", nbInvalidObjects, kObjName);
  }

  const auto nbUnsortedObjectsRemoved = erase_if(vec, [&earliestPossibleTime](const auto& obj) {
    if (obj.time() < earliestPossibleTime) {
      return true;
    }
    earliestPossibleTime = obj.time();
    return false;
  });

  if (nbUnsortedObjectsRemoved != 0) {
    log::error("{} {}(s) are not in chronological order", nbUnsortedObjectsRemoved, kObjName);
  }

  if (!vec.empty()) {
    stats.timeWindow = TimeWindow(vec.front().time(), vec.back().time());
  }
  stats.nbError = nbInvalidObjects + nbUnsortedObjectsRemoved;
  stats.nbSuccessful -= stats.nbError;

  return stats;
}

}  // namespace

TradeRangeStats MarketTraderEngine::validateRange(MarketOrderBookVector& marketOrderBooks,
                                                  PublicTradeVector& publicTrades) {
  TimePoint earliestPossibleTime;
  if (_lastMarketOrderBook.market().isDefined()) {
    earliestPossibleTime = _lastMarketOrderBook.time();
  }

  TradeRangeStats tradeRangeStats;
  tradeRangeStats.marketOrderBookStats = ValidateRange(marketOrderBooks, earliestPossibleTime);
  tradeRangeStats.publicTradeStats = ValidateRange(publicTrades, earliestPossibleTime);

  return tradeRangeStats;
}

TradeRangeStats MarketTraderEngine::validateRange(MarketOrderBookVector&& marketOrderBooks,
                                                  PublicTradeVector&& publicTrades) {
  const TradeRangeStats tradeRangeStats = validateRange(marketOrderBooks, publicTrades);

  if (!marketOrderBooks.empty()) {
    _lastMarketOrderBook = std::move(marketOrderBooks.back());
  }

  return tradeRangeStats;
}

TradeRangeStats MarketTraderEngine::tradeRange(MarketOrderBookVector&& marketOrderBooks,
                                               PublicTradeVector&& publicTrades) {
  // Full validation is left to 'validateRange', but market traders and orders placement need the limit prices of both
  // sides. They do not exist for empty order books, which are returned by failed queries.
  using std::erase_if;
  const auto nbIgnoredOrderBooks = static_cast<int32_t>(
      erase_if(marketOrderBooks, [](const MarketOrderBook& marketOrderBook) { return !marketOrderBook.isTwoSided(); }));
  if (nbIgnoredOrderBooks != 0) {
    log::error("[{}] on {} ignores {} order book(s) without both bids and asks", _marketTrader->name(), _market,
               nbIgnoredOrderBooks);
  }

  // Other errors are not counted here as it is for unchecked launch
  TradeRangeStats tradeRangeStats{
      {TradeRangeResultsStats{TimeWindow{}, static_cast<int32_t>(marketOrderBooks.size()), nbIgnoredOrderBooks}},
      TradeRangeResultsStats{TimeWindow{}, static_cast<int32_t>(publicTrades.size()), 0}};

  if (marketOrderBooks.empty()) {
    return tradeRangeStats;
  }

  const auto fromOrderBooksTime = marketOrderBooks.front().time();
  const auto toOrderBooksTime = marketOrderBooks.back().time();

  tradeRangeStats.marketOrderBookStats.timeWindow = TimeWindow(fromOrderBooksTime, toOrderBooksTime);

  if (!publicTrades.empty()) {
    tradeRangeStats.publicTradeStats.timeWindow = TimeWindow(publicTrades.front().time(), publicTrades.back().time());
  }

  // There is one call per turn in live mode
  log::log(_isLive ? log::level::debug : log::level::info, "[{}] at {} on {} replaying {} order books and {} trades",
           _marketTrader->name(), TimeToString(fromOrderBooksTime), _market, marketOrderBooks.size(),
           publicTrades.size());

  if (_startValue.isDefault()) {
    _startValue = _startAmountQuote + (_startAmountBase.toNeutral() * marketOrderBooks.front().highestBidPrice());
  }

  // Append the new order books to the ones kept from previous calls, as the market trader may need some history which
  // is not in the given range (live mode provides order books one by one).
  auto orderBookPos = _marketOrderBooks.size();
  _marketOrderBooks.insert(_marketOrderBooks.end(), std::make_move_iterator(marketOrderBooks.begin()),
                           std::make_move_iterator(marketOrderBooks.end()));

  // Rolling window of data provided to underlying market trader with data up to latest market order book.
  MarketDataView marketDataView(publicTrades.data(), publicTrades.data() + publicTrades.size());

  for (; orderBookPos < _marketOrderBooks.size(); ++orderBookPos) {
    const MarketOrderBook& marketOrderBook = _marketOrderBooks[orderBookPos];

    // First check opened orders status with new market order book data that may match some
    checkOpenedOrdersMatching(marketOrderBook);

    if (_status == Status::kTrading && isProfitAndLossOutOfBounds(marketOrderBook)) {
      _status = Status::kClosingPosition;
    }

    if (_status == Status::kTrading) {
      // We expect market data (order books and trades) to be sorted by time.
      // Advance the market data view iterator until including all data until last market order book time stamp.
      marketDataView.advance(advanceHistory(orderBookPos));

      executeMarketTraderCommand(marketOrderBook, marketDataView);
    } else if (_status == Status::kClosingPosition) {
      closePosition(marketOrderBook);
    }
  }

  _lastMarketOrderBook = _marketOrderBooks.back();

  dropObsoleteMarketOrderBooks();

  return tradeRangeStats;
}

void MarketTraderEngine::executeMarketTraderCommand(const MarketOrderBook& marketOrderBook,
                                                    const MarketDataView& marketDataView) {
  // Call the user algorithm trading engine and retrieve its decision for next move
  const TraderCommand traderCommand = _marketTrader->trade(marketDataView);

  switch (traderCommand.type()) {
    case TraderCommand::Type::kWait:
      break;
    case TraderCommand::Type::kBuy: {
      const MonetaryAmount from = _marketTraderEngineState.computeBuyFrom(traderCommand);

      if (from > 0) {
        // Attempt to place an order without any available amount, do nothing instead
        buy(marketOrderBook, from, traderCommand.priceStrategy());
      }
      break;
    }
    case TraderCommand::Type::kSell: {
      const MonetaryAmount volume = _marketTraderEngineState.computeSellVolume(traderCommand);

      if (volume > 0) {
        // Attempt to place an order without any available amount, do nothing instead
        sell(marketOrderBook, volume, traderCommand.priceStrategy());
      }
      break;
    }
    case TraderCommand::Type::kUpdatePrice:
      updatePrice(marketOrderBook, traderCommand);
      break;
    case TraderCommand::Type::kCancel:
      cancelCommand(traderCommand.orderId());
      break;
    default:
      throw exception("Unsupported trader command {}", static_cast<int>(traderCommand.type()));
  }
}

MonetaryAmount MarketTraderEngine::computeProfitAndLoss(const MarketOrderBook& marketOrderBook) const {
  MonetaryAmount baseAmountDelta = _marketTraderEngineState.availableBaseAmount() - _startAmountBase;
  MonetaryAmount quoteAmountDelta = _marketTraderEngineState.availableQuoteAmount() - _startAmountQuote;

  for (const OpenedOrder& openedOrder : _marketTraderEngineState.openedOrders()) {
    if (openedOrder.side() == TradeSide::sell) {
      baseAmountDelta += openedOrder.remainingVolume();
    } else {
      quoteAmountDelta += openedOrder.remainingVolume().toNeutral() * openedOrder.price();
    }
  }

  // How to compute gain / losses ?
  // Let's say we have {x1 XXX + y1 YYY} at the beginning, XXX-YYY being the market,
  // and {x2 XXX + y2 YYY} at the end.
  // The idea is that we speculate on the YYY currency on this market (we want to increase our YYY amount).
  // The formula used to compute gains / losses is the following:
  //   (y2 - y1) YYY + conversion((x2 - x1) XXX)->YYY +  at market price of given market order book.
  const auto [_, avgPrice] = marketOrderBook.avgPriceAndMatchedAmountTaker(baseAmountDelta.abs());

  return quoteAmountDelta + (baseAmountDelta.toNeutral() * avgPrice);
}

bool MarketTraderEngine::isProfitAndLossOutOfBounds(const MarketOrderBook& marketOrderBook) const {
  if (!_isLive || _startValue == 0) {
    return false;
  }

  const MonetaryAmount profitAndLoss = computeProfitAndLoss(marketOrderBook);
  const double percentage = (100 * profitAndLoss.toDouble()) / _startValue.toDouble();
  if (percentage > _profitAndLossBounds.minPercentage && percentage < _profitAndLossBounds.maxPercentage) {
    return false;
  }

  log::warn("[{}] on {} ({}) stops because its profit and loss is {} ({:.2f} % of {})", _marketTrader->name(), _market,
            EnumToString(_exchangeNameEnum), profitAndLoss, percentage, _startValue);
  return true;
}

void MarketTraderEngine::closePosition(const MarketOrderBook& marketOrderBook) {
  cancelAllOrders();

  // Start base amount is not sold: the profit and loss does not depend on the price anymore without the bought amount
  const auto computeBoughtAmount = [this] { return _marketTraderEngineState.availableBaseAmount() - _startAmountBase; };
  const auto hasOpenedOrders = [this] { return !_marketTraderEngineState.openedOrders().empty(); };

  if (hasOpenedOrders()) {
    // Their amounts are not known yet, wait for next turn
    return;
  }

  const MonetaryAmount boughtAmount = computeBoughtAmount();
  if (boughtAmount > 0) {
    if (_nbUnmatchedClosingOrders != 0 && boughtAmount < _lastClosingAmount) {
      // Previous order has been matched, at least partially
      _nbUnmatchedClosingOrders = 0;
    }
    if (_nbUnmatchedClosingOrders >= kNbMaxUnmatchedClosingOrders) {
      log::error("[{}] on {} ({}) is unable to sell the remaining {} after {} tries", _marketTrader->name(), _market,
                 EnumToString(_exchangeNameEnum), boughtAmount, _nbUnmatchedClosingOrders);
      _status = Status::kStopped;
      return;
    }

    ++_nbUnmatchedClosingOrders;
    _lastClosingAmount = boughtAmount;

    // It may be matched only partially if the order book is too small, the remaining part is sold at next turns
    sell(marketOrderBook, boughtAmount, PriceStrategy::taker);
  }

  if (!hasOpenedOrders() && computeBoughtAmount() <= 0) {
    _status = Status::kStopped;
  }
}

bool MarketTraderEngine::tryCancelAllOrders() {
  cancelAllOrders();

  const auto hasOpenedOrders = [this] { return !_marketTraderEngineState.openedOrders().empty(); };
  if (hasOpenedOrders()) {
    // Only possible with an order executor. The cancel also fails if the order has just been closed.
    queryExecutedOrders(Clock::now());
  }
  return !hasOpenedOrders();
}

void CancelAllOrders(std::span<MarketTraderEngine* const> marketTraderEngines) {
  vector<MarketTraderEngine*> remainingEngines(marketTraderEngines.begin(), marketTraderEngines.end());
  for (int tryPos = 0; tryPos < kNbMaxFinalCancelTries; ++tryPos) {
    if (tryPos != 0) {
      std::this_thread::sleep_for(kDurationBetweenFinalCancelTries);
    }
    const auto [first, last] = std::ranges::remove_if(remainingEngines, [](MarketTraderEngine* pEngine) {
      try {
        return pEngine->tryCancelAllOrders();
      } catch (const std::exception& e) {
        log::error("Unable to cancel the orders of {}: {}", pEngine->market(), e.what());
        return false;
      }
    });
    remainingEngines.erase(first, last);
    if (remainingEngines.empty()) {
      break;
    }
  }
}

MarketTradingResult MarketTraderEngine::finalizeAndComputeResult() {
  tryCancelAllOrders();

  for (const OpenedOrder& openedOrder : _marketTraderEngineState.openedOrders()) {
    log::error("[{}] on {} ({}) is unable to cancel {} order {} of {} @ {}, please check it manually",
               _marketTrader->name(), _market, EnumToString(_exchangeNameEnum), EnumToString(openedOrder.side()),
               openedOrder.id(), openedOrder.originalVolume(), openedOrder.price());
  }

  MonetaryAmount profitAndLoss(0, _market.quote());
  if (_lastMarketOrderBook.market().isNeutral()) {
    log::debug("Calling finalize on a market trader engine that has not been run");
  } else {
    profitAndLoss = computeProfitAndLoss(_lastMarketOrderBook);
  }

  const auto closedOrdersSpan = _marketTraderEngineState.closedOrders();

  return {_marketTrader->name(), _startAmountBase, _startAmountQuote, profitAndLoss,
          ClosedOrderVector(closedOrdersSpan.begin(), closedOrdersSpan.end())};
}

void MarketTraderEngine::buy(const MarketOrderBook& marketOrderBook, MonetaryAmount from, PriceStrategy priceStrategy) {
  NewOrder newOrder;
  newOrder.from = from;
  newOrder.matchedVolume = MonetaryAmount(0, _market.base());
  newOrder.side = TradeSide::buy;
  newOrder.priceStrategy = priceStrategy;

  switch (priceStrategy) {
    case PriceStrategy::maker:
      newOrder.price = marketOrderBook.highestBidPrice();
      newOrder.volume = MonetaryAmount(from / newOrder.price, _market.base());
      break;
    case PriceStrategy::nibble:
      newOrder.price = marketOrderBook.lowestAskPrice();
      newOrder.volume = MonetaryAmount(from / newOrder.price, _market.base());
      newOrder.matchedVolume = std::min(marketOrderBook.amountAtAskPrice(), newOrder.volume);
      break;
    case PriceStrategy::taker: {
      // For a buy, 'from' is a quote amount: avgPriceAndMatchedAmountTaker then returns the matched quote
      // amount (what we actually spend) along with the average price. The base volume effectively bought is
      // therefore matchedQuoteAmount / avgPrice. We must add base (not quote) to the available base amount,
      // and only debit the quote actually spent (this also handles partial fills on a shallow order book).
      const auto [matchedQuoteAmount, avgPrice] = marketOrderBook.avgPriceAndMatchedAmountTaker(from);
      if (matchedQuoteAmount == 0) {
        return;
      }
      newOrder.from = matchedQuoteAmount;
      newOrder.price = avgPrice;
      newOrder.volume = MonetaryAmount(matchedQuoteAmount / avgPrice, _market.base());
      newOrder.matchedVolume = newOrder.volume;
      break;
    }
    default:
      throw exception("Unsupported price strategy {}", static_cast<int>(priceStrategy));
  }

  placeOrder(newOrder, marketOrderBook.time());
}

void MarketTraderEngine::sell(const MarketOrderBook& marketOrderBook, MonetaryAmount volume,
                              PriceStrategy priceStrategy) {
  NewOrder newOrder;
  newOrder.from = volume;
  newOrder.volume = volume;
  newOrder.matchedVolume = MonetaryAmount(0, _market.base());
  newOrder.side = TradeSide::sell;
  newOrder.priceStrategy = priceStrategy;

  switch (priceStrategy) {
    case PriceStrategy::maker:
      newOrder.price = marketOrderBook.lowestAskPrice();
      break;
    case PriceStrategy::nibble:
      newOrder.price = marketOrderBook.highestBidPrice();
      newOrder.matchedVolume = std::min(marketOrderBook.amountAtBidPrice(), volume);
      break;
    case PriceStrategy::taker: {
      const auto [totalMatchedAmount, avgPrice] = marketOrderBook.avgPriceAndMatchedAmountTaker(volume);
      if (totalMatchedAmount == 0) {
        return;
      }
      newOrder.from = totalMatchedAmount;
      newOrder.volume = totalMatchedAmount;
      newOrder.price = avgPrice;
      newOrder.matchedVolume = totalMatchedAmount;
      break;
    }
    default:
      throw exception("Unsupported price strategy {}", static_cast<int>(priceStrategy));
  }

  placeOrder(newOrder, marketOrderBook.time());
}

void MarketTraderEngine::placeOrder(const NewOrder& newOrder, TimePoint placedTime) {
  if (_orderExecutor) {
    const OpenedOrder order(_marketTraderEngineState.nextOrderId(), MonetaryAmount(0, _market.base()), newOrder.volume,
                            newOrder.price, placedTime, newOrder.side);

    logOrder("places", _marketTraderEngineState.lastOrderId(), newOrder.side, newOrder.volume, newOrder.price);

    const api::OrderInfo orderInfo =
        _orderExecutor->placeOrder(order.id(), newOrder.side, newOrder.from, newOrder.price, newOrder.priceStrategy);
    updateExecutedOrder(order, orderInfo, placedTime);
    return;
  }

  const auto feeType = newOrder.priceStrategy == PriceStrategy::maker ? schema::ExchangeTradeFeesConfig::FeeType::Maker
                                                                      : schema::ExchangeTradeFeesConfig::FeeType::Taker;
  const MonetaryAmount remainingVolume = newOrder.volume - newOrder.matchedVolume;

  if (newOrder.side == TradeSide::buy) {
    _marketTraderEngineState.placeBuyOrder(_exchangeConfig, placedTime, remainingVolume, newOrder.price,
                                           newOrder.matchedVolume, newOrder.from, feeType);
  } else {
    _marketTraderEngineState.placeSellOrder(_exchangeConfig, placedTime, remainingVolume, newOrder.price,
                                            newOrder.matchedVolume, feeType);
  }

  const int32_t orderId = _marketTraderEngineState.lastOrderId();
  logOrder("places", orderId, newOrder.side, newOrder.volume, newOrder.price);
  if (newOrder.matchedVolume != 0) {
    logOrder("matches", orderId, newOrder.side, newOrder.matchedVolume, newOrder.price);
  }
}

void MarketTraderEngine::updatePrice(const MarketOrderBook& marketOrderBook, TraderCommand traderCommand) {
  const auto orderIdIt = _marketTraderEngineState.findOpenedOrder(traderCommand.orderId());
  const TradeSide tradeSide = orderIdIt->side();
  const MonetaryAmount price = orderIdIt->price();

  const MonetaryAmount remainingVolume = cancelOrder(traderCommand.orderId());
  if (remainingVolume == 0) {
    return;
  }

  switch (tradeSide) {
    case TradeSide::buy:
      buy(marketOrderBook,
          std::min(remainingVolume.toNeutral() * price, _marketTraderEngineState.availableQuoteAmount()),
          traderCommand.priceStrategy());
      break;
    case TradeSide::sell:
      sell(marketOrderBook, remainingVolume, traderCommand.priceStrategy());
      break;
    default:
      throw exception("Unsupported trade side");
  }
}

void MarketTraderEngine::cancelCommand(int32_t orderId) {
  if (orderId == TraderCommand::kAllOrdersId) {
    cancelAllOrders();
  } else {
    cancelOrder(orderId);
  }
}

MonetaryAmount MarketTraderEngine::cancelOrder(int32_t orderId) {
  // Copy the order as it will be removed from the opened ones
  const OpenedOrder order = *_marketTraderEngineState.findOpenedOrder(orderId);
  MonetaryAmount remainingVolume = order.remainingVolume();

  if (_orderExecutor) {
    const api::OrderInfo orderInfo = _orderExecutor->cancelOrder(order.id());
    updateExecutedOrder(order, orderInfo, Clock::now());

    if (!orderInfo.isClosed) {
      return MonetaryAmount(0, _market.base());
    }
    remainingVolume = computeUnmatchedVolume(order, orderInfo.tradedAmounts);
  } else {
    _marketTraderEngineState.cancelOpenedOrder(orderId);
  }

  logOrder("cancels", orderId, order.side(), remainingVolume, order.price());

  return remainingVolume;
}

MonetaryAmount MarketTraderEngine::computeUnmatchedVolume(const OpenedOrder& order,
                                                          const TradedAmounts& tradedAmounts) const {
  using FeeType = schema::ExchangeTradeFeesConfig::FeeType;

  const MonetaryAmount zeroVolume(0, _market.base());
  const MonetaryAmount originalVolume = order.originalVolume();
  const MonetaryAmount unmatchedVolume =
      std::max(originalVolume - MatchedVolume(order.side(), tradedAmounts), zeroVolume);
  if (order.side() == TradeSide::sell || unmatchedVolume == 0) {
    return unmatchedVolume;
  }

  // The volume received by a buy is net of fees, they should not be mistaken for an unmatched part.
  const auto& tradeFees = _exchangeConfig.tradeFees;
  const MonetaryAmount minFullyMatchedVolume =
      std::min(tradeFees.applyFee(originalVolume, FeeType::Maker), tradeFees.applyFee(originalVolume, FeeType::Taker));
  if (tradedAmounts.to >= minFullyMatchedVolume) {
    return zeroVolume;
  }

  // The spent amount does not depend on the configured fees, but it is lower than expected if the order has been
  // matched at a better price: take the most restrictive of both.
  const MonetaryAmount unspentAmount = (originalVolume.toNeutral() * order.price()) - tradedAmounts.from;
  if (unspentAmount <= 0) {
    return zeroVolume;
  }
  return std::min(unmatchedVolume, MonetaryAmount(unspentAmount / order.price(), _market.base()));
}

void MarketTraderEngine::cancelAllOrders() {
  const auto openedOrders = _marketTraderEngineState.openedOrders();
  if (!_orderExecutor) {
    for (const OpenedOrder& openedOrder : openedOrders) {
      logOrder("cancels", StringToIntegral<int32_t>(openedOrder.id()), openedOrder.side(),
               openedOrder.remainingVolume(), openedOrder.price());
    }
    _marketTraderEngineState.cancelAllOpenedOrders();
    return;
  }

  // Copy the orders as they will be removed from the opened ones
  for (const OpenedOrder& openedOrder : OpenedOrderVector(openedOrders.begin(), openedOrders.end())) {
    cancelOrder(StringToIntegral<int32_t>(openedOrder.id()));
  }
}

void MarketTraderEngine::checkOpenedOrdersMatching(const MarketOrderBook& marketOrderBook) {
  if (_orderExecutor) {
    queryExecutedOrders(marketOrderBook.time());
    return;
  }

  _newlyClosedOrders.clear();
  for (const OpenedOrder& openedOrder : _marketTraderEngineState.openedOrders()) {
    // The opened order was in the order book before the ones that match it, so it is matched at its own price even if
    // the new limit price is better.
    const MonetaryAmount price = openedOrder.price();
    const MonetaryAmount newMatchedVolume =
        marketOrderBook.avgPriceAndMatchedVolume(openedOrder.side(), openedOrder.remainingVolume(), price).amount;
    if (newMatchedVolume == 0) {
      continue;
    }

    logOrder("matches", StringToIntegral<int32_t>(openedOrder.id()), openedOrder.side(), newMatchedVolume, price);

    _marketTraderEngineState.countMatchedPart(_exchangeConfig, openedOrder, price, newMatchedVolume,
                                              marketOrderBook.time());

    if (newMatchedVolume == openedOrder.remainingVolume()) {
      _newlyClosedOrders.push_back(openedOrder);
    } else {
      _marketTraderEngineState.adjustOpenedOrderRemainingVolume(openedOrder, newMatchedVolume);
    }
  }

  _marketTraderEngineState.eraseClosedOpenedOrders(_newlyClosedOrders);
}

void MarketTraderEngine::queryExecutedOrders(TimePoint queryTime) {
  // Copy the orders as they are updated during the iteration
  const auto openedOrders = _marketTraderEngineState.openedOrders();
  for (const OpenedOrder& openedOrder : OpenedOrderVector(openedOrders.begin(), openedOrders.end())) {
    updateExecutedOrder(openedOrder, _orderExecutor->queryOrder(openedOrder.id()), queryTime);
  }
}

void MarketTraderEngine::updateExecutedOrder(const OpenedOrder& order, const api::OrderInfo& orderInfo,
                                             TimePoint updateTime) {
  const ClosedOrder* pUpdatedClosedOrder = _marketTraderEngineState.updateExecutedOrder(order, orderInfo, updateTime);

  // The order executor knows the exact amounts, including the fees
  _marketTraderEngineState._availableBaseAmount = _orderExecutor->availableBaseAmount();
  _marketTraderEngineState._availableQuoteAmount = _orderExecutor->availableQuoteAmount();

  if (pUpdatedClosedOrder != nullptr) {
    logOrder("matches", StringToIntegral<int32_t>(order.id()), order.side(), pUpdatedClosedOrder->matchedVolume(),
             pUpdatedClosedOrder->price());
  }
}

void MarketTraderEngine::logOrder(std::string_view action, int32_t orderId, TradeSide tradeSide, MonetaryAmount volume,
                                  MonetaryAmount price) const {
  // There may be a lot of orders in replay mode
  log::log(_isLive ? log::level::info : log::level::debug, "[{}] on {} ({}) {} {}{} order {}: {} @ {}",
           _marketTrader->name(), _market, _isLive ? EnumToString(_exchangeNameEnum) : "replay", action,
           _orderExecutor ? "" : "simulated ", EnumToString(tradeSide), orderId, volume, price);
}

std::span<const MarketOrderBook> MarketTraderEngine::advanceHistory(MarketOrderBookVector::size_type orderBookPos) {
  const TimePoint historyStartTime = _marketOrderBooks[orderBookPos].time() - _marketTrader->historyDuration();

  if (_historyBegPos < orderBookPos && _marketOrderBooks[orderBookPos - 1U].time() < historyStartTime) {
    // No past order book in the whole history duration: restart from scratch, otherwise the market trader would believe
    // that its history is complete whereas it only contains the current order book.
    _historyBegPos = orderBookPos;
  }

  // Keep one order book at or before the start of the history, so that it is entirely covered
  while (_historyBegPos < orderBookPos && _marketOrderBooks[_historyBegPos + 1U].time() <= historyStartTime) {
    ++_historyBegPos;
  }

  return std::span<const MarketOrderBook>(_marketOrderBooks)
      .subspan(_historyBegPos, orderBookPos - _historyBegPos + 1U);
}

void MarketTraderEngine::dropObsoleteMarketOrderBooks() {
  // Wait for at least half of the order books to be obsolete, so that the cost of moving the other ones is amortized
  if (_historyBegPos < _marketOrderBooks.size() - _historyBegPos) {
    return;
  }

  // Use a new vector instead of an erase to release the memory of the large chunks loaded in replay mode
  _marketOrderBooks = MarketOrderBookVector(std::make_move_iterator(_marketOrderBooks.begin() + _historyBegPos),
                                            std::make_move_iterator(_marketOrderBooks.end()));
  _historyBegPos = 0;
}

}  // namespace cct
