#include "rsi-trader.hpp"

#include <string_view>

#include "abstract-market-trader.hpp"
#include "basic-stats.hpp"
#include "market-data-view.hpp"
#include "market-trader-engine-state.hpp"
#include "marketorderbook.hpp"
#include "timedef.hpp"
#include "trader-command.hpp"
#include "tradeside.hpp"

namespace cct {

RsiMarketTrader::RsiMarketTrader(const MarketTraderEngineState& marketTraderEngineState) noexcept
    : AbstractMarketTrader(kName, marketTraderEngineState) {}

RsiMarketTrader::RsiMarketTrader(std::string_view name, const MarketTraderEngineState& marketTraderEngineState,
                                 const Parameters& parameters) noexcept
    : AbstractMarketTrader(name, marketTraderEngineState), _parameters(parameters) {}

TraderCommand RsiMarketTrader::trade(const MarketDataView& marketDataView) {
  const MarketOrderBook& orderBook = marketDataView.currentMarketOrderBook();
  const TimePoint now = orderBook.time();

  // Throttle the (expensive) RSI evaluation to the decision interval.
  if (now - _lastDecisionTime < _parameters.decisionInterval) {
    return TraderCommand::Wait();
  }
  _lastDecisionTime = now;

  const TimePoint oldestTime = now - historyDuration();

  // Require the full lookback window to be covered before trading (warm-up at the start of the engine).
  if (marketDataView.pastMarketOrderBooks().front().time() > oldestTime) {
    return TraderCommand::Wait();
  }

  const BasicStats basicStats(marketDataView);
  const double rsi = basicStats.relativeStrengthIndexFromMarketOrderBooks(oldestTime, _parameters.samplingPeriod);
  if (rsi < 0.0) {
    return TraderCommand::Wait();
  }

  const bool isOversold = rsi <= _parameters.oversold;
  if (!isOversold && rsi < _parameters.overbought) {
    return TraderCommand::Wait();
  }

  // Oversold: buy base with available quote. Overbought: sell base for quote.
  const TradeSide side = isOversold ? TradeSide::buy : TradeSide::sell;
  if (marketTraderEngineState().lastOrderSide() == side) {
    // We are already heavy base / heavy quote
    return TraderCommand::Wait();
  }
  return TraderCommand::Place(side, _parameters.intensityPercent, _parameters.priceStrategy);
}

}  // namespace cct
