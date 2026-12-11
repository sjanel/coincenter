#include "market-data-view.hpp"

#include <algorithm>
#include <span>

#include "marketorderbook.hpp"
#include "publictrade.hpp"
#include "timedef.hpp"

namespace cct {

MarketDataView::MarketDataView(const PublicTrade* pPublicTradesBeg, const PublicTrade* pPublicTradesEnd) noexcept
    : _pPublicTradesBeg(pPublicTradesBeg),
      _pPublicTradesEnd(pPublicTradesEnd),
      _pCurrentTradesBeg(pPublicTradesBeg),
      _pCurrentTradesEnd(pPublicTradesEnd) {}

void MarketDataView::advance(std::span<const MarketOrderBook> orderBooks) {
  _orderBooks = orderBooks;

  // Advance the public trades iterator until we reach one that occurred after our current market order book
  _pCurrentTradesBeg = _pCurrentTradesEnd;
  _pCurrentTradesEnd =
      std::partition_point(_pCurrentTradesBeg, _pPublicTradesEnd,
                           [marketOrderBookTs = currentMarketOrderBook().time()](const auto& publicTrade) {
                             return publicTrade.time() < marketOrderBookTs;
                           });
}

}  // namespace cct