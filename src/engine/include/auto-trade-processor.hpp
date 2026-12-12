#pragma once

#include <array>
#include <unordered_map>

#include "auto-trade-config.hpp"
#include "cct_smallvector.hpp"
#include "cct_vector.hpp"
#include "exchange-names.hpp"
#include "market-trader-engine.hpp"
#include "market.hpp"
#include "queryresulttypes.hpp"
#include "timedef.hpp"

namespace cct {
class AutoTradeOptions;
class CoincenterInfo;

class AutoTradeProcessor {
 public:
  using ArrayOfMarketTraderEnginesPerMarketMap =
      std::array<std::unordered_map<Market, MarketTraderEngine>, kNbSupportedExchanges>;

  explicit AutoTradeProcessor(const AutoTradeOptions& autoTradeOptions);

  struct SelectedMarket {
    ExchangeNames privateExchangeNames;
    Market market;

    using trivially_relocatable = is_trivially_relocatable<ExchangeNames>::type;
  };

  using SelectedMarketVector = SmallVector<SelectedMarket, kTypicalNbPrivateAccounts>;

  /// Returns the markets that should be queried now, at most one per exchange.
  /// Waits until the next query time of all markets if it is too early to query any of them.
  SelectedMarketVector computeSelectedMarkets();

  /// Creates one market trader engine per market.
  /// @param balancePerExchange available amounts of the accounts, used only for the start amounts that are percentages.
  [[nodiscard]] ArrayOfMarketTraderEnginesPerMarketMap createMarketTraderEngines(
      const CoincenterInfo& coincenterInfo, const BalancePerExchange& balancePerExchange) const;

 private:
  struct MarketStatus {
    TimePoint nextQueryTime() const { return lastQueryTime + pMarketAutoTradeOptions->repeatTime.duration; }

    ExchangeNames privateExchangeNames;
    Market market;
    TimePoint lastQueryTime;
    const schema::AutoTradeMarketConfig* pMarketAutoTradeOptions{};

    using trivially_relocatable = is_trivially_relocatable<ExchangeNames>::type;
  };

  using MarketStatusVector = vector<MarketStatus>;

  struct ExchangeStatus {
    MarketStatusVector marketStatusVector;
    const schema::AutoTradeExchangeConfig* pPublicExchangeAutoTradeOptions{};
    ExchangeNameEnum exchangeNameEnum;

    using trivially_relocatable = is_trivially_relocatable<MarketStatusVector>::type;
  };

  using ExchangeStatusVector = SmallVector<ExchangeStatus, kTypicalNbPrivateAccounts>;

  ExchangeStatusVector _exchangeStatusVector;
  TimePoint _startTs = Clock::now();
  TimePoint _ts{_startTs};
};
}  // namespace cct