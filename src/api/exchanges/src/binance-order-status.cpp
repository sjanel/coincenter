#include "binance-order-status.hpp"

#include <algorithm>
#include <span>
#include <string_view>

#include "binance-schema.hpp"
#include "cct_log.hpp"
#include "currencycode.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "tradedamounts.hpp"
#include "tradeinfo.hpp"
#include "tradeside.hpp"

namespace cct::api {

bool IsBinanceOrderClosed(std::string_view status) {
  // https://github.com/binance/binance-spot-api-docs/blob/master/enums.md#order-status-status
  static constexpr std::string_view kClosedStatuses[] = {"FILLED", "CANCELED", "REJECTED", "EXPIRED",
                                                         "EXPIRED_IN_MATCH"};
  return std::ranges::contains(kClosedStatuses, status);
}

TradedAmounts ComputeBinanceTradedAmounts(const TradeContext& tradeContext,
                                          std::span<const schema::binance::V3NewOrderFills> orderTrades,
                                          MonetaryAmount executedQty, MonetaryAmount cummulativeQuoteQty) {
  const Market mk = tradeContext.market;
  const bool isSell = tradeContext.side == TradeSide::sell;

  MonetaryAmount matchedVolume(0, mk.base());
  MonetaryAmount matchedCost(0, mk.quote());

  TradedAmounts fees(tradeContext.fromCur(), tradeContext.toCur());

  for (const auto& trade : orderTrades) {
    const MonetaryAmount price(trade.price, mk.quote());
    const MonetaryAmount quantity(trade.qty, mk.base());
    const MonetaryAmount fee(trade.commission, trade.commissionAsset);

    log::debug("Gross {} has been matched at {} price, with a fee of {}", quantity, price, fee);

    matchedVolume += quantity;
    matchedCost += quantity.toNeutral() * price;

    if (fee.currencyCode() == fees.from.currencyCode()) {
      fees.from += fee;
    } else if (fee.currencyCode() == fees.to.currencyCode()) {
      fees.to += fee;
    } else {
      log::debug("Fee is deduced from {} which is outside {}, do not count it in this trade", fee.currencyStr(), mk);
    }
  }

  const MonetaryAmount totalVolume(executedQty, mk.base());
  if (matchedVolume < totalVolume) {
    log::warn("Trades of {} are missing in Binance answer ({} / {}), their fees are ignored", mk, matchedVolume,
              totalVolume);
    matchedVolume = totalVolume;
    matchedCost = std::max(matchedCost, MonetaryAmount(cummulativeQuoteQty, mk.quote()));
  }

  const TradedAmounts grossAmounts =
      isSell ? TradedAmounts(matchedVolume, matchedCost) : TradedAmounts(matchedCost, matchedVolume);

  return {grossAmounts.from + fees.from, grossAmounts.to - fees.to};
}

}  // namespace cct::api
