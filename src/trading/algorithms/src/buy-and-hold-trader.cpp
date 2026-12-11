#include "buy-and-hold-trader.hpp"

#include "abstract-market-trader.hpp"
#include "market-data-view.hpp"
#include "market-trader-engine-state.hpp"
#include "priceoptionsdef.hpp"
#include "trader-command.hpp"
#include "tradeside.hpp"

namespace cct {

BuyAndHoldMarketTrader::BuyAndHoldMarketTrader(const MarketTraderEngineState& marketTraderEngineState) noexcept
    : AbstractMarketTrader(kName, marketTraderEngineState) {}

TraderCommand BuyAndHoldMarketTrader::trade([[maybe_unused]] const MarketDataView& marketDataView) {
  // Rely on the orders actually executed by the engine, as a command may not lead to an order.
  if (!marketTraderEngineState().closedOrders().empty()) {
    return TraderCommand::Wait();
  }
  return TraderCommand::Place(TradeSide::buy, 100, PriceStrategy::taker);
}

}  // namespace cct
