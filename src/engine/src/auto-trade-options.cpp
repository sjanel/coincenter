#include "auto-trade-options.hpp"

#include <algorithm>
#include <ranges>
#include <string_view>
#include <utility>

#include "auto-trade-config.hpp"
#include "cct_invalid_argument_exception.hpp"
#include "exchange-name-enum.hpp"
#include "exchange-names.hpp"
#include "exchangename.hpp"
#include "tradedefinitions.hpp"

namespace cct {

namespace {
void Validate(const schema::AutoTradeStopCriterion& stopCriterion) {
  using Type = schema::AutoTradeStopCriteriaType;

  const schema::AutoTradeStopCriteriaValue& value = stopCriterion.value;

  switch (stopCriterion.type) {
    case Type::duration:
      if (!value.isDuration()) {
        throw invalid_argument("Stop criterion 'duration' should be a duration, like '4h'");
      }
      break;
    case Type::protectLoss:
      if (value.isDuration() || value.maxEvolutionPercentage() >= 0) {
        throw invalid_argument("Stop criterion 'protectLoss' should be a negative percentage, like '-30%'");
      }
      break;
    case Type::secureProfit:
      if (value.isDuration() || value.maxEvolutionPercentage() <= 0) {
        throw invalid_argument("Stop criterion 'secureProfit' should be a positive percentage, like '80%'");
      }
      break;
    default:
      throw invalid_argument("Unknown stop criterion type {}", static_cast<int>(stopCriterion.type));
  }
}
}  // namespace

AutoTradeOptions::AutoTradeOptions(schema::AutoTradeConfig&& autoTradeConfig, bool forceSimulation)
    : _autoTradeConfig(std::move(autoTradeConfig)) {
  for (schema::AutoTradeExchangeConfig& exchangeConfig : _autoTradeConfig | std::views::values) {
    for (schema::AutoTradeMarketConfig& marketConfig : exchangeConfig | std::views::values) {
      std::ranges::for_each(marketConfig.stopCriteria, Validate);
      if (forceSimulation) {
        marketConfig.tradeMode = TradeMode::simulation;
      }
    }
  }
}

ExchangeNames AutoTradeOptions::exchangeNames() const {
  ExchangeNames exchangeNames;
  for (const auto& [exchangeNameEnum, publicExchangeAutoTradeOptions] : _autoTradeConfig) {
    const int posPublicExchangeName = exchangeNames.size();
    for (const auto& [market, autoTradeMarketConfig] : publicExchangeAutoTradeOptions) {
      const int posMarket = exchangeNames.size();
      for (std::string_view account : autoTradeMarketConfig.accounts) {
        ExchangeName exchangeName(exchangeNameEnum, account);
        const auto it = std::find(exchangeNames.begin() + posPublicExchangeName, exchangeNames.end(), exchangeName);
        if (it == exchangeNames.end()) {
          exchangeNames.push_back(std::move(exchangeName));
        } else if (it >= exchangeNames.begin() + posMarket) {
          throw invalid_argument("Duplicated account {} for exchange {}", account, exchangeName.name());
        }
      }
    }
  }
  return exchangeNames;
}

ExchangeNameEnumVector AutoTradeOptions::publicExchanges() const {
  ExchangeNameEnumVector exchanges;
  for (ExchangeNameEnum publicExchangeName : _autoTradeConfig | std::views::keys) {
    exchanges.emplace_back(publicExchangeName);
  }
  std::ranges::sort(exchanges);
  return exchanges;
}

bool AutoTradeOptions::hasPercentageStartAmounts() const {
  return std::ranges::any_of(_autoTradeConfig | std::views::values, [](const auto& publicExchangeAutoTradeOptions) {
    return std::ranges::any_of(
        publicExchangeAutoTradeOptions | std::views::values, [](const schema::AutoTradeMarketConfig& marketConfig) {
          return !marketConfig.accounts.empty() &&
                 (marketConfig.baseStartAmount.isPercentage() || marketConfig.quoteStartAmount.isPercentage());
        });
  });
}

bool AutoTradeOptions::hasRealTradeMode() const {
  return std::ranges::any_of(_autoTradeConfig | std::views::values, [](const auto& exchangeConfig) {
    return std::ranges::any_of(exchangeConfig | std::views::values,
                               [](const auto& marketConfig) { return marketConfig.tradeMode == TradeMode::real; });
  });
}

AutoTradeOptions::AccountAutoTradeOptionsPtrVector AutoTradeOptions::accountAutoTradeOptionsPtr(
    std::string_view publicExchangeName) const {
  AccountAutoTradeOptionsPtrVector accountAutoTradeOptionsPtr;
  for (const auto& [exchangeNameEnum, publicExchangeAutoTradeOptions] : _autoTradeConfig) {
    if (kSupportedExchanges[static_cast<int>(exchangeNameEnum)] == publicExchangeName) {
      accountAutoTradeOptionsPtr.emplace_back(&publicExchangeAutoTradeOptions);
    }
  }
  return accountAutoTradeOptionsPtr;
}

const schema::AutoTradeExchangeConfig& AutoTradeOptions::operator[](ExchangeNameEnum exchangeNameEnum) const {
  const auto it = std::ranges::find_if(_autoTradeConfig, [exchangeNameEnum](const auto& exchangeConfig) {
    return exchangeConfig.first == exchangeNameEnum;
  });
  if (it == _autoTradeConfig.end()) {
    throw exception("No auto trade options for exchange {}", kSupportedExchanges[static_cast<int>(exchangeNameEnum)]);
  }
  return it->second;
}

}  // namespace cct