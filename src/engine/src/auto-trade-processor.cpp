#include "auto-trade-processor.hpp"

#include <algorithm>
#include <chrono>
#include <string_view>
#include <thread>

#include "auto-trade-config.hpp"
#include "auto-trade-options.hpp"
#include "cct_exception.hpp"
#include "cct_log.hpp"
#include "coincenterinfo.hpp"
#include "currencycode.hpp"
#include "enum-string.hpp"
#include "exchange-config.hpp"
#include "exchange-name-enum.hpp"
#include "exchange-names.hpp"
#include "exchange.hpp"
#include "exchangename.hpp"
#include "monetaryamount.hpp"
#include "queryresulttypes.hpp"
#include "timedef.hpp"
#include "timestring.hpp"

namespace cct {

AutoTradeProcessor::AutoTradeProcessor(const AutoTradeOptions& autoTradeOptions)
    : _exchangeStatusVector(autoTradeOptions.publicExchanges().size()) {
  int publicExchangePos = 0;
  for (const auto& [exchangeNameEnum, publicExchangeAutoTradeOptions] : autoTradeOptions) {
    ExchangeStatus& selectedExchangesStatus = _exchangeStatusVector[publicExchangePos];
    selectedExchangesStatus.pPublicExchangeAutoTradeOptions = &publicExchangeAutoTradeOptions;
    selectedExchangesStatus.exchangeNameEnum = exchangeNameEnum;
    for (const auto& [market, marketAutoTradeOptions] : publicExchangeAutoTradeOptions) {
      MarketStatus& marketStatus = selectedExchangesStatus.marketStatusVector.emplace_back();

      marketStatus.market = market;
      marketStatus.pMarketAutoTradeOptions = &marketAutoTradeOptions;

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
    selectedMarketVector.emplace_back(selectedMarketStatus.privateExchangeNames, selectedMarketStatus.market);
  }

  if (selectedMarketVector.empty() && earliestQueryTime != TimePoint::max()) {
    log::debug("Sleeping until {}", TimeToString(earliestQueryTime));
    std::this_thread::sleep_until(earliestQueryTime + std::chrono::milliseconds(1));
    selectedMarketVector = computeSelectedMarkets();
    if (selectedMarketVector.empty()) {
      log::error("Waiting sufficient time should return at least one market for the next turn");
    }
  }

  return selectedMarketVector;
}

AutoTradeProcessor::ArrayOfMarketTraderEnginesPerMarketMap AutoTradeProcessor::createMarketTraderEngines(
    const CoincenterInfo& coincenterInfo, const BalancePerExchange& balancePerExchange) const {
  ArrayOfMarketTraderEnginesPerMarketMap marketTraderEngines;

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

      log::info("Auto trade {} on {} starts with {} and {}", marketStatus.market, EnumToString(exchangeNameEnum),
                baseStartAmount, quoteStartAmount);
    }
  }

  return marketTraderEngines;
}

}  // namespace cct