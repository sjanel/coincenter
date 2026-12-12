#pragma once

#include <algorithm>
#include <array>
#include <unordered_map>

#include "auto-trade-config.hpp"
#include "cct_smallvector.hpp"
#include "cct_vector.hpp"
#include "exchange-name-enum.hpp"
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
    Market market;
    ExchangeNameEnum exchangeNameEnum;
    bool isExpired;  // its maximum trading duration is reached
  };

  using SelectedMarketVector = SmallVector<SelectedMarket, kTypicalNbPrivateAccounts>;

  /// Returns the markets that should be queried now, at most one per exchange.
  /// Waits until the next query time of all markets if it is too early to query any of them.
  /// Returned vector is empty if there are no more markets, or if a stop signal has been received.
  SelectedMarketVector computeSelectedMarkets();

  /// Given market will not be selected anymore.
  void removeMarket(ExchangeNameEnum exchangeNameEnum, Market market);

  /// Given market will not expire anymore, for instance because its position should be closed first.
  void ignoreEndTime(ExchangeNameEnum exchangeNameEnum, Market market);

  /// Creates one market trader engine per market, in live mode.
  /// Orders are executed on the accounts only for the markets in real trade mode.
  /// @param balancePerExchange available amounts of the accounts, used only for the start amounts that are percentages
  ///                           and for the markets in real trade mode.
  [[nodiscard]] ArrayOfMarketTraderEnginesPerMarketMap createMarketTraderEngines(
      const CoincenterInfo& coincenterInfo, const BalancePerExchange& balancePerExchange) const;

 private:
  struct MarketStatus {
    TimePoint nextQueryTime() const {
      return std::min(lastQueryTime + pMarketAutoTradeOptions->repeatTime.duration, endTime);
    }

    ExchangeNames privateExchangeNames;
    Market market;
    TimePoint lastQueryTime;
    TimePoint endTime{TimePoint::max()};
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
};
}  // namespace cct