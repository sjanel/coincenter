#pragma once

#include <map>

#include "auto-trade-config.hpp"
#include "cct_fixedcapacityvector.hpp"
#include "cct_smallvector.hpp"
#include "cct_vector.hpp"
#include "exchange-name-enum.hpp"
#include "exchange-names.hpp"
#include "exchangename.hpp"

namespace cct {

class AutoTradeOptions {
 public:
  using AccountAutoTradeOptionsPtrVector =
      SmallVector<const schema::AutoTradeExchangeConfig*, kTypicalNbPrivateAccounts>;

  struct MarketExchanges {
    Market market;
    ExchangeNames privateExchangeNames;
    const schema::AutoTradeMarketConfig* pMarketAutoTradeOptions{};
  };

  using MarketStatusVector = vector<MarketExchanges>;

  struct MarketExchangeOptions {
    MarketStatusVector marketStatusVector;
  };

  struct PublicExchangeMarketOptions {
    ExchangeName publicExchangeName;
    MarketExchangeOptions marketExchangeOptions;
  };

  using PublicExchangeMarketOptionsVector = FixedCapacityVector<schema::AutoTradeExchangeConfig, kNbSupportedExchanges>;

  AutoTradeOptions() noexcept = default;

  /// Creates the options from given configuration, an exception is thrown if a stop criterion is invalid.
  /// @param forceSimulation if true, orders of all markets are simulated whatever their configured trade mode.
  explicit AutoTradeOptions(schema::AutoTradeConfig&& autoTradeConfig, bool forceSimulation = false);

  auto begin() const { return _autoTradeConfig.begin(); }
  auto end() const { return _autoTradeConfig.end(); }

  ExchangeNames exchangeNames() const;

  ExchangeNameEnumVector publicExchanges() const;

  /// Tells whether at least one start amount is a percentage of the available amount of the accounts.
  bool hasPercentageStartAmounts() const;

  /// Tells whether real orders are placed on the accounts for at least one market.
  bool hasRealTradeMode() const;

  AccountAutoTradeOptionsPtrVector accountAutoTradeOptionsPtr(std::string_view publicExchangeName) const;

  const schema::AutoTradeExchangeConfig& operator[](ExchangeNameEnum exchangeNameEnum) const;

 private:
  schema::AutoTradeConfig _autoTradeConfig;
};

}  // namespace cct