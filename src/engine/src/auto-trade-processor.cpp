#include "auto-trade-processor.hpp"

#include <algorithm>
#include <chrono>
#include <memory>
#include <span>
#include <string_view>
#include <thread>
#include <utility>

#include "abstract-order-executor.hpp"
#include "accounts-order-executor.hpp"
#include "auto-trade-config.hpp"
#include "auto-trade-options.hpp"
#include "cct_exception.hpp"
#include "cct_invalid_argument_exception.hpp"
#include "cct_log.hpp"
#include "coincenterinfo.hpp"
#include "currencycode.hpp"
#include "enum-string.hpp"
#include "exchange-config.hpp"
#include "exchange-name-enum.hpp"
#include "exchange-names.hpp"
#include "exchange.hpp"
#include "exchangename.hpp"
#include "market-trader-engine.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "queryresulttypes.hpp"
#include "signal-handler.hpp"
#include "timedef.hpp"
#include "timestring.hpp"
#include "tradedefinitions.hpp"

namespace cct {

namespace {
/// Returns the time at which the trading should end according to the stop criteria.
TimePoint ComputeEndTime(TimePoint startTime, std::span<const schema::AutoTradeStopCriterion> stopCriteria) {
  TimePoint endTime = TimePoint::max();
  for (const schema::AutoTradeStopCriterion& stopCriterion : stopCriteria) {
    if (stopCriterion.type == schema::AutoTradeStopCriteriaType::duration) {
      endTime = std::min(endTime, startTime + stopCriterion.value.duration());
    }
  }
  return endTime;
}

ProfitAndLossBounds ComputeProfitAndLossBounds(std::span<const schema::AutoTradeStopCriterion> stopCriteria) {
  ProfitAndLossBounds bounds;
  for (const schema::AutoTradeStopCriterion& stopCriterion : stopCriteria) {
    switch (stopCriterion.type) {
      case schema::AutoTradeStopCriteriaType::protectLoss:
        bounds.minPercentage = std::max(bounds.minPercentage, stopCriterion.value.maxEvolutionPercentage());
        break;
      case schema::AutoTradeStopCriteriaType::secureProfit:
        bounds.maxPercentage = std::min(bounds.maxPercentage, stopCriterion.value.maxEvolutionPercentage());
        break;
      default:
        break;
    }
  }
  return bounds;
}

/// Sleep until given time, or until a stop signal is received.
void SleepUntil(TimePoint wakeUpTime) {
  static constexpr Duration kMaxSleepDuration = std::chrono::milliseconds(500);

  for (TimePoint now = Clock::now(); now < wakeUpTime && !IsStopRequested(); now = Clock::now()) {
    std::this_thread::sleep_for(std::min<Duration>(wakeUpTime - now, kMaxSleepDuration));
  }
}
}  // namespace

AutoTradeProcessor::AutoTradeProcessor(const AutoTradeOptions& autoTradeOptions)
    : _exchangeStatusVector(autoTradeOptions.publicExchanges().size()) {
  const TimePoint startTime = Clock::now();
  int publicExchangePos = 0;
  for (const auto& [exchangeNameEnum, publicExchangeAutoTradeOptions] : autoTradeOptions) {
    ExchangeStatus& selectedExchangesStatus = _exchangeStatusVector[publicExchangePos];
    selectedExchangesStatus.pPublicExchangeAutoTradeOptions = &publicExchangeAutoTradeOptions;
    selectedExchangesStatus.exchangeNameEnum = exchangeNameEnum;
    for (const auto& [market, marketAutoTradeOptions] : publicExchangeAutoTradeOptions) {
      MarketStatus& marketStatus = selectedExchangesStatus.marketStatusVector.emplace_back();

      marketStatus.market = market;
      marketStatus.pMarketAutoTradeOptions = &marketAutoTradeOptions;
      marketStatus.endTime = ComputeEndTime(startTime, marketAutoTradeOptions.stopCriteria);

      for (std::string_view account : marketAutoTradeOptions.accounts) {
        marketStatus.privateExchangeNames.emplace_back(exchangeNameEnum, account);
      }
    }
    ++publicExchangePos;
  }
}

namespace {
/// Computes the absolute start amount of a market traded by given accounts.
MonetaryAmount ComputeStartAmount(const schema::AutoTradeStartAmount& autoTradeStartAmount, ExchangeNameSpan accounts,
                                  const BalancePerExchange& balancePerExchange) {
  if (!autoTradeStartAmount.isPercentage()) {
    return autoTradeStartAmount.amount();
  }

  const MonetaryAmount percentage = autoTradeStartAmount.amount().toNeutral();
  const CurrencyCode currencyCode = autoTradeStartAmount.amount().currencyCode();

  MonetaryAmount availableAmount(0, currencyCode);
  for (const ExchangeName& account : accounts) {
    const auto it = std::ranges::find_if(balancePerExchange, [&account](const auto& exchangeBalance) {
      return exchangeBalance.first->matches(account);
    });
    if (it == balancePerExchange.end()) {
      throw exception("Unable to compute start amount {}%{}, no balance found for account {}", percentage, currencyCode,
                      account);
    }
    availableAmount += it->second.get(currencyCode);
  }

  const MonetaryAmount startAmount = (availableAmount * percentage) / 100;
  if (startAmount == 0) {
    log::warn("Start amount {}%{} is 0 as {} is available", percentage, currencyCode, availableAmount);
  }
  return startAmount;
}
}  // namespace

AutoTradeProcessor::SelectedMarketVector AutoTradeProcessor::computeSelectedMarkets() {
  SelectedMarketVector selectedMarketVector;

  const auto ts = Clock::now();
  TimePoint earliestQueryTime = TimePoint::max();

  for (ExchangeStatus& exchangeStatus : _exchangeStatusVector) {
    auto& marketStatusVector = exchangeStatus.marketStatusVector;

    if (marketStatusVector.empty()) {
      continue;
    }

    // The market to query is the one with the earliest next query time. It's not necessarily the one which has not been
    // queried for the longest time, as each market has its own repeat time.
    MarketStatus& selectedMarketStatus =
        *std::ranges::min_element(marketStatusVector, {}, &MarketStatus::nextQueryTime);
    const TimePoint nextQueryTime = selectedMarketStatus.nextQueryTime();
    if (nextQueryTime > ts) {
      earliestQueryTime = std::min(earliestQueryTime, nextQueryTime);
      continue;
    }

    selectedMarketStatus.lastQueryTime = ts;
    selectedMarketVector.emplace_back(selectedMarketStatus.market, exchangeStatus.exchangeNameEnum,
                                      ts >= selectedMarketStatus.endTime);
  }

  if (selectedMarketVector.empty() && earliestQueryTime != TimePoint::max()) {
    log::debug("Sleeping until {}", TimeToString(earliestQueryTime));
    SleepUntil(earliestQueryTime + std::chrono::milliseconds(1));
    if (IsStopRequested()) {
      return selectedMarketVector;
    }
    selectedMarketVector = computeSelectedMarkets();
    if (selectedMarketVector.empty() && !IsStopRequested()) {
      log::error("Waiting sufficient time should return at least one market for the next turn");
    }
  }

  return selectedMarketVector;
}

void AutoTradeProcessor::removeMarket(ExchangeNameEnum exchangeNameEnum, Market market) {
  for (ExchangeStatus& exchangeStatus : _exchangeStatusVector) {
    if (exchangeStatus.exchangeNameEnum == exchangeNameEnum) {
      const auto [first, last] = std::ranges::remove(exchangeStatus.marketStatusVector, market, &MarketStatus::market);
      exchangeStatus.marketStatusVector.erase(first, last);
    }
  }
}

void AutoTradeProcessor::ignoreEndTime(ExchangeNameEnum exchangeNameEnum, Market market) {
  for (ExchangeStatus& exchangeStatus : _exchangeStatusVector) {
    if (exchangeStatus.exchangeNameEnum == exchangeNameEnum) {
      const auto it = std::ranges::find(exchangeStatus.marketStatusVector, market, &MarketStatus::market);
      if (it != exchangeStatus.marketStatusVector.end()) {
        it->endTime = TimePoint::max();
      }
    }
  }
}

AutoTradeProcessor::ArrayOfMarketTraderEnginesPerMarketMap AutoTradeProcessor::createMarketTraderEngines(
    const CoincenterInfo& coincenterInfo, const BalancePerExchange& balancePerExchange) const {
  ArrayOfMarketTraderEnginesPerMarketMap marketTraderEngines;

  // Amounts that are not yet reserved by a market in real trade mode
  BalancePerExchange remainingBalancePerExchange = balancePerExchange;

  for (const ExchangeStatus& exchangeStatus : _exchangeStatusVector) {
    const schema::AutoTradeExchangeConfig& publicExchangeAutoTradeOptions =
        *exchangeStatus.pPublicExchangeAutoTradeOptions;

    const ExchangeNameEnum exchangeNameEnum = exchangeStatus.exchangeNameEnum;
    const schema::ExchangeConfig& exchangeConfig = coincenterInfo.exchangeConfig(exchangeNameEnum);

    auto& marketTraderEngineMap = marketTraderEngines[static_cast<int>(exchangeNameEnum)];

    for (const MarketStatus& marketStatus : exchangeStatus.marketStatusVector) {
      const auto marketIt = publicExchangeAutoTradeOptions.find(marketStatus.market);
      if (marketIt == publicExchangeAutoTradeOptions.end()) {
        throw exception("Should not happen - market not found in account auto trade options");
      }
      const schema::AutoTradeMarketConfig& autoTradeMarketConfig = marketIt->second;

      const MonetaryAmount baseStartAmount = ComputeStartAmount(autoTradeMarketConfig.baseStartAmount,
                                                                marketStatus.privateExchangeNames, balancePerExchange);
      const MonetaryAmount quoteStartAmount = ComputeStartAmount(autoTradeMarketConfig.quoteStartAmount,
                                                                 marketStatus.privateExchangeNames, balancePerExchange);

      const auto [it, isInserted] = marketTraderEngineMap.emplace(
          marketStatus.market,
          MarketTraderEngine(exchangeConfig, marketStatus.market, baseStartAmount, quoteStartAmount));
      if (!isInserted) {
        throw exception("Should not happen - market already exists in market trader engines");
      }

      const bool isRealTradeMode = autoTradeMarketConfig.tradeMode == TradeMode::real;
      std::unique_ptr<AbstractOrderExecutor> orderExecutor;
      if (isRealTradeMode) {
        if (marketStatus.privateExchangeNames.empty()) {
          throw invalid_argument("Real orders need at least one account for {} on {}", marketStatus.market,
                                 EnumToString(exchangeNameEnum));
        }
        orderExecutor = std::make_unique<AccountsOrderExecutor>(
            marketStatus.market, ReserveStartAmounts(marketStatus.privateExchangeNames, baseStartAmount,
                                                     quoteStartAmount, remainingBalancePerExchange));
      }

      it->second.startLiveMode(exchangeNameEnum, ComputeProfitAndLossBounds(autoTradeMarketConfig.stopCriteria),
                               std::move(orderExecutor));

      log::log(isRealTradeMode ? log::level::warn : log::level::info,
               "Auto trade {} on {} starts with {} and {}, with {} orders", marketStatus.market,
               EnumToString(exchangeNameEnum), baseStartAmount, quoteStartAmount,
               isRealTradeMode ? "REAL" : "simulated");
    }
  }

  return marketTraderEngines;
}

}  // namespace cct