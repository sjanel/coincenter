#include "upbitpublicapi.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string_view>
#include <utility>

#include "apiquerytypeenum.hpp"
#include "cachedresult.hpp"
#include "cct_log.hpp"
#include "cct_string.hpp"
#include "coincenterinfo.hpp"
#include "currencycode.hpp"
#include "currencycodeset.hpp"
#include "currencyexchangeflatset.hpp"
#include "exchange-name-enum.hpp"
#include "exchangepublicapi.hpp"
#include "exchangepublicapitypes.hpp"
#include "fiatconverter.hpp"
#include "file.hpp"
#include "httpclient.hpp"
#include "httppostdata.hpp"
#include "httprequestoptions.hpp"
#include "httprequesttype.hpp"
#include "market.hpp"
#include "marketorderbook.hpp"
#include "monetary-amount-vector.hpp"
#include "monetaryamount.hpp"
#include "monetaryamountbycurrencyset.hpp"
#include "order-book-line.hpp"
#include "permanentrequestoptions.hpp"
#include "public-trade-vector.hpp"
#include "read-json.hpp"
#include "request-retry.hpp"
#include "timedef.hpp"
#include "tradeside.hpp"
#include "upbit-schema.hpp"
#include "withdraw-fees-file-schema.hpp"

namespace cct::api {
namespace {

template <class T>
T PublicQuery(HttpClient& httpClient, std::string_view endpoint, HttpPostData&& postData = HttpPostData()) {
  RequestRetry requestRetry(httpClient, HttpRequestOptions(HttpRequestType::kGet, std::move(postData)));
  return schema::upbit::GetOrValueInitialized<T>(requestRetry, endpoint).first;
}

}  // namespace

UpbitPublic::UpbitPublic(const CoincenterInfo& config, FiatConverter& fiatConverter, CommonAPI& commonAPI)
    : ExchangePublic(ExchangeNameEnum::upbit, fiatConverter, commonAPI, config),
      _httpClient(kUrlBase, config.metricGatewayPtr(), permanentHttpRequestOptionsBuilder().build(),
                  config.getRunMode()),
      _marketsCache(
          CachedResultOptions(exchangeConfig().query.getUpdateFrequency(QueryType::markets), _cachedResultVault),
          _httpClient, exchangeConfig().asset),
      _tradableCurrenciesCache(
          CachedResultOptions(exchangeConfig().query.getUpdateFrequency(QueryType::currencies), _cachedResultVault),
          _httpClient, _marketsCache),
      _withdrawalFeesCache(
          CachedResultOptions(exchangeConfig().query.getUpdateFrequency(QueryType::withdrawalFees), _cachedResultVault),
          name(), config.dataDir()),
      _allOrderBooksCache(
          CachedResultOptions(exchangeConfig().query.getUpdateFrequency(QueryType::allOrderBooks), _cachedResultVault),
          _httpClient, _marketsCache),
      _orderbookCache(
          CachedResultOptions(exchangeConfig().query.getUpdateFrequency(QueryType::orderBook), _cachedResultVault),
          _httpClient),
      _tradedVolumeCache(
          CachedResultOptions(exchangeConfig().query.getUpdateFrequency(QueryType::tradedVolume), _cachedResultVault),
          _httpClient),
      _tickerCache(
          CachedResultOptions(exchangeConfig().query.getUpdateFrequency(QueryType::lastPrice), _cachedResultVault),
          _httpClient) {}

bool UpbitPublic::healthCheck() {
  auto result = PublicQuery<schema::upbit::V1Tickers>(_httpClient, "/v1/ticker", {{"markets", "KRW-BTC"}});
  return !result.empty() && result.front().timestamp != 0;
}

std::optional<MonetaryAmount> UpbitPublic::queryWithdrawalFee(CurrencyCode currencyCode) {
  const auto& map = _withdrawalFeesCache.get();
  auto it = map.find(currencyCode);
  if (it == map.end()) {
    return {};
  }
  return *it;
}

CurrencyExchangeFlatSet UpbitPublic::TradableCurrenciesFunc::operator()() {
  const MarketSet& markets = _marketsCache.get();
  CurrencyExchangeFlatSet currencies;
  for (Market mk : markets) {
    currencies.emplace(mk.base(), mk.base(), mk.base());
    currencies.emplace(mk.quote(), mk.quote(), mk.quote());
  }
  log::warn("Retrieved {} Upbit currencies with partial information", currencies.size());
  log::warn("Public API of Upbit does not provide deposit / withdrawal access");
  log::warn("Use Upbit private API to get full withdrawal and deposit statuses");
  return currencies;
}

bool UpbitPublic::CheckCurrencyCode(CurrencyCode standardCode, const CurrencyCodeSet& excludedCurrencies) {
  if (excludedCurrencies.contains(standardCode)) {
    // Forbidden currency, do not consider its market
    log::trace("Discard {} excluded by config", standardCode);
    return false;
  }
  return true;
}

MarketSet UpbitPublic::MarketsFunc::operator()() {
  auto result = PublicQuery<schema::upbit::V1MarketAll>(_httpClient, "/v1/market/all", {{"isDetails", "true"}});
  const CurrencyCodeSet& excludedCurrencies = _assetConfig.allExclude;
  MarketSet ret;
  ret.reserve(static_cast<MarketSet::size_type>(result.size()));
  for (const auto& marketDetails : result) {
    std::string_view marketStr = marketDetails.market;
    if (!marketDetails.market_warning.empty() && marketDetails.market_warning != "NONE") {
      log::error("Discard Upbit market {} as it has a warning", marketStr, marketDetails.market_warning);
      continue;
    }
    // Upbit markets are inverted
    auto dashPos = marketStr.find('-');
    if (dashPos == std::string_view::npos) {
      log::error("Unable to parse Upbit market {}", marketStr);
      continue;
    }
    std::string_view quote = marketStr.substr(0, dashPos);
    if (quote.size() > CurrencyCode::kMaxLen) {
      log::error("Discard Upbit market {} as quote currency is too long", marketStr);
      continue;
    }
    std::string_view base = marketStr.substr(dashPos + 1);
    if (base.size() > CurrencyCode::kMaxLen) {
      log::error("Discard Upbit market {} as base currency is too long", marketStr);
      continue;
    }
    if (!CheckCurrencyCode(base, excludedCurrencies) || !CheckCurrencyCode(quote, excludedCurrencies)) {
      continue;
    }
    Market market(base, quote);
    log::debug("Retrieved Upbit market {}", market);
    ret.emplace(std::move(market));
  }
  log::info("Retrieved {} markets from Upbit", ret.size());
  return ret;
}

MonetaryAmountByCurrencySet UpbitPublic::WithdrawalFeesFunc::operator()() const {
  MonetaryAmountVector fees;
  File withdrawFeesFile(_dataDir, File::Type::kStatic, "withdrawfees.json", File::IfError::kThrow);
  auto jsonDataStr = withdrawFeesFile.readAll();
  schema::WithdrawFeesFile obj;
  ReadExactJsonOrThrow(jsonDataStr, obj);

  auto upbitIt = obj.find(ExchangeNameEnum::upbit);
  if (upbitIt != obj.end()) {
    for (const auto& [cur, value] : upbitIt->second) {
      MonetaryAmount ma(value, cur);
      log::debug("Updated Upbit withdrawal fees {}", ma);
      fees.push_back(ma);
    }
  }

  log::info("Updated Upbit withdrawal fees for {} coins", fees.size());
  return MonetaryAmountByCurrencySet(std::move(fees));
}

namespace {

template <class OutputType>
OutputType ParseOrderBooks(const schema::upbit::V1Orderbooks& result, int depth) {
  OutputType ret;
  const auto time = Clock::now();

  MarketOrderBookLines orderBookLines;

  for (const auto& marketDetails : result) {
    std::string_view marketStr = marketDetails.market;
    std::size_t dashPos = marketStr.find('-');
    if (dashPos == std::string_view::npos) {
      log::error("Unable to parse order book json for market {}", marketStr);
      continue;
    }

    /// Remember, Upbit markets are inverted, quote first then base
    CurrencyCode quote(marketStr.substr(0, dashPos));
    CurrencyCode base(marketStr.substr(dashPos + 1));
    Market market(base, quote);

    const auto& orderBookLinesJson = marketDetails.orderbook_units;

    orderBookLines.clear();
    orderBookLines.reserve(orderBookLinesJson.size() * 2U);

    for (const auto& orderbookDetails : orderBookLinesJson | std::ranges::views::take(depth)) {
      // Amounts are not strings, but doubles
      MonetaryAmount askPri(orderbookDetails.ask_price, quote);
      MonetaryAmount bidPri(orderbookDetails.bid_price, quote);
      MonetaryAmount askVol(orderbookDetails.ask_size, base);
      MonetaryAmount bidVol(orderbookDetails.bid_size, base);

      orderBookLines.pushAsk(askVol, askPri);
      orderBookLines.pushBid(bidVol, bidPri);
    }
    if (std::cmp_less(orderBookLines.size() / 2, depth)) {
      log::warn("Upbit does not support orderbook depth larger than {}", orderBookLines.size() / 2);
    }
    if constexpr (std::is_same_v<OutputType, MarketOrderBookMap>) {
      MarketOrderBook orderBook(time, market, orderBookLines);
      if (orderBook.nbAskPrices() == 0 || orderBook.nbBidPrices() == 0) {
        log::warn("Discard Upbit order book for {} without both bid and ask prices", market);
        continue;
      }
      ret.insert_or_assign(market, std::move(orderBook));
    } else {
      ret = MarketOrderBook(time, market, orderBookLines);
    }
  }
  if constexpr (std::is_same_v<OutputType, MarketOrderBookMap>) {
    if (ret.size() > 1) {
      log::info("Retrieved {} order books from Upbit", ret.size());
    }
  }

  return ret;
}
}  // namespace

MarketOrderBookMap UpbitPublic::AllOrderBooksFunc::operator()(int depth) {
  // Keep the request URI comfortably below CloudFront's limit even for the longest supported currency codes.
  static constexpr int kMaxMarketsPerRequest = 200;
  const MarketSet& markets = _marketsCache.get();
  MarketOrderBookMap ret;
  ret.reserve(markets.size());
  string marketsStr;
  int nbMarkets = 0;
  auto queryBatch = [&]() {
    const schema::upbit::V1Orderbooks orderBooks =
        PublicQuery<schema::upbit::V1Orderbooks>(_httpClient, "/v1/orderbook", {{"markets", marketsStr}});
    if (orderBooks.empty()) {
      log::error("Unable to retrieve Upbit order books for a batch of {} markets", nbMarkets);
      return false;
    }
    MarketOrderBookMap batch = ParseOrderBooks<MarketOrderBookMap>(orderBooks, depth);
    ret.merge(batch);
    marketsStr.clear();
    nbMarkets = 0;
    return true;
  };
  for (Market mk : markets) {
    if (!marketsStr.empty()) {
      marketsStr.push_back(',');
    }
    marketsStr.append(ReverseMarketStr(mk));
    if (++nbMarkets == kMaxMarketsPerRequest && !queryBatch()) {
      return {};
    }
  }
  if (nbMarkets != 0 && !queryBatch()) {
    return {};
  }
  return ret;
}

MarketOrderBook UpbitPublic::OrderBookFunc::operator()(Market mk, int depth) {
  return ParseOrderBooks<MarketOrderBook>(
      PublicQuery<schema::upbit::V1Orderbooks>(_httpClient, "/v1/orderbook", {{"markets", ReverseMarketStr(mk)}}),
      depth);
}

MonetaryAmount UpbitPublic::TradedVolumeFunc::operator()(Market mk) {
  auto result = PublicQuery<schema::upbit::V1CandlesDay>(_httpClient, "/v1/candles/days",
                                                         {{"count", 1}, {"market", ReverseMarketStr(mk)}});
  double last24hVol = result.empty() ? 0 : result.front().candle_acc_trade_volume;
  return MonetaryAmount(last24hVol, mk.base());
}

PublicTradeVector UpbitPublic::queryLastTrades(Market mk, int nbTrades) {
  auto result = PublicQuery<schema::upbit::V1TradesTicks>(_httpClient, "/v1/trades/ticks",
                                                          {{"count", nbTrades}, {"market", ReverseMarketStr(mk)}});

  PublicTradeVector ret;
  ret.reserve(static_cast<PublicTradeVector::size_type>(result.size()));

  for (const auto& detail : result) {
    MonetaryAmount amount(detail.trade_volume, mk.base());
    MonetaryAmount price(detail.trade_price, mk.quote());
    int64_t millisecondsSinceEpoch = detail.timestamp;
    TradeSide tradeSide = detail.ask_bid == schema::upbit::V1TradesTick::AskBid::BID ? TradeSide::buy : TradeSide::sell;

    ret.emplace_back(tradeSide, amount, price, TimePoint(milliseconds(millisecondsSinceEpoch)));
  }
  std::ranges::sort(ret);
  return ret;
}

MonetaryAmount UpbitPublic::TickerFunc::operator()(Market mk) {
  auto result = PublicQuery<schema::upbit::V1TradesTicks>(_httpClient, "/v1/trades/ticks",
                                                          {{"count", 1}, {"market", ReverseMarketStr(mk)}});
  double lastPrice = result.empty() ? 0 : result.front().trade_price;
  return MonetaryAmount(lastPrice, mk.quote());
}

MonetaryAmount UpbitPublic::SanitizeVolume(MonetaryAmount vol, MonetaryAmount pri) {
  // Upbit can return this error for big trades:
  // "최대매수금액 1000000000.0 KRW 보다 작은 주문을 입력해 주세요."
  // It means that total value of the order should not exceed 1000000000 KRW.
  // Let's adjust volume to avoid this issue.
  static constexpr MonetaryAmount kMaximumOrderValue = MonetaryAmount(1000000000, CurrencyCode("KRW"));
  MonetaryAmount ret = vol;
  if (pri.currencyCode() == kMaximumOrderValue.currencyCode() && vol.toNeutral() * pri > kMaximumOrderValue) {
    log::debug("{} / {} = {}", kMaximumOrderValue, pri, kMaximumOrderValue / pri);
    ret = MonetaryAmount(kMaximumOrderValue / pri, vol.currencyCode());
    log::debug("Order too big, decrease volume {} to {}", vol, ret);
  } else {
    /// Value found in this page:
    /// https://cryptoexchangenews.net/2021/02/upbit-notes-information-on-changing-the-minimum-order-amount-at-krw-market-to-stabilize-the/
    /// confirmed with some tests. However, it could change in the future.
    static constexpr std::array kMinOrderAmounts = {MonetaryAmount(5000, "KRW"),
                                                    MonetaryAmount(5, "BTC", 4)};  // 5000 KRW or 0.0005 BTC is min
    for (MonetaryAmount minOrderAmount : kMinOrderAmounts) {
      if (vol.currencyCode() == minOrderAmount.currencyCode()) {
        if (vol < minOrderAmount) {
          ret = minOrderAmount;
          break;
        }
      } else if (pri.currencyCode() == minOrderAmount.currencyCode()) {
        MonetaryAmount orderAmount(vol.toNeutral() * pri);
        // vol * pri = minOrderAmount, vol = minOrderAmount / pri
        if (orderAmount < minOrderAmount) {
          ret = MonetaryAmount(minOrderAmount / pri, vol.currencyCode());
          break;
        }
      }
    }
  }
  if (ret != vol) {
    log::warn("Sanitize volume {} -> {}", vol, ret);
  }
  return ret;
}

}  // namespace cct::api
