#include <gtest/gtest.h>

#include <iterator>
#include <string_view>

#include "amount-price.hpp"
#include "cct_format.hpp"
#include "cct_string.hpp"
#include "coincenterinfo.hpp"
#include "commonapi.hpp"
#include "default-data-dir.hpp"
#include "fiatconverter.hpp"
#include "kucoinpublicapi.hpp"
#include "loadconfiguration.hpp"
#include "market.hpp"
#include "marketorderbook.hpp"
#include "monetaryamount.hpp"
#include "runmodes.hpp"
#include "timedef.hpp"

namespace cct::api {

class KucoinPublicOrderBookTest : public ::testing::Test {
 protected:
  /// Prepare a Kucoin order book response with 'nbLines' bids (1000, 999, ...) and 'nbLines' asks (1001, 1002, ...),
  /// both from best to worst price as Kucoin does. The amount of each line is its 1-based position from the best price.
  void setResponse(std::string_view endpoint, int nbLines) {
    string bids;
    string asks;
    for (int linePos = 0; linePos < nbLines; ++linePos) {
      if (linePos != 0) {
        bids.push_back(',');
        asks.push_back(',');
      }
      cct::format_to(std::back_inserter(bids), R"(["{}","{}"])", 1000 - linePos, linePos + 1);
      cct::format_to(std::back_inserter(asks), R"(["{}","{}"])", 1001 + linePos, linePos + 1);
    }

    string query(endpoint);
    query.append("?symbol=BTC-USDT");

    string response = R"({"code":"200000","data":{"time":1797029708269,"sequence":"42632614090","bids":[)";
    response.append(bids);
    response.append(R"(],"asks":[)");
    response.append(asks);
    response.append("]}}");

    exchangePublic._httpClient.setOverridenQueryResponses({{query, response}});
  }

  /// Check that the order book is made of the 'expectedNbLinesPerSide' best bids and asks of the response.
  static void ExpectBestPrices(const MarketOrderBook& orderBook, int expectedNbLinesPerSide) {
    ASSERT_TRUE(orderBook.isValid());

    EXPECT_EQ(orderBook.nbBidPrices(), expectedNbLinesPerSide);
    EXPECT_EQ(orderBook.nbAskPrices(), expectedNbLinesPerSide);

    // From best to worst price, for both sides
    for (int linePos = 1; linePos <= expectedNbLinesPerSide; ++linePos) {
      const AmountPrice bid = orderBook[-linePos];
      const AmountPrice ask = orderBook[linePos];

      EXPECT_EQ(bid.price, MonetaryAmount(1001 - linePos, "USDT"));
      EXPECT_EQ(bid.amount, MonetaryAmount(linePos, "BTC"));
      EXPECT_EQ(ask.price, MonetaryAmount(1000 + linePos, "USDT"));
      EXPECT_EQ(ask.amount, MonetaryAmount(linePos, "BTC"));
    }
  }

  LoadConfiguration loadConfig{kDefaultDataDir, LoadConfiguration::ExchangeConfigFileType::kTest};
  CoincenterInfo coincenterInfo{settings::RunMode::kQueryResponseOverriden, loadConfig};
  FiatConverter fiatConverter{coincenterInfo, Duration::max(), Reader(), Reader()};
  CommonAPI commonAPI{coincenterInfo, Duration::max()};
  KucoinPublic exchangePublic{coincenterInfo, fiatConverter, commonAPI};
  Market market{"BTC", "USDT"};
};

TEST_F(KucoinPublicOrderBookTest, DefaultDepthKeepsBestPrices) {
  setResponse("/api/v1/market/orderbook/level2_20", 20);
  ExpectBestPrices(exchangePublic.queryOrderBook(market), MarketOrderBook::kDefaultDepth);
}

TEST_F(KucoinPublicOrderBookTest, DepthOfOneKeepsBestPrices) {
  setResponse("/api/v1/market/orderbook/level2_20", 20);
  ExpectBestPrices(exchangePublic.queryOrderBook(market, 1), 1);
}

TEST_F(KucoinPublicOrderBookTest, FullDepth) {
  setResponse("/api/v1/market/orderbook/level2_20", 20);
  ExpectBestPrices(exchangePublic.queryOrderBook(market, 20), 20);
}

TEST_F(KucoinPublicOrderBookTest, LargeDepthKeepsBestPrices) {
  setResponse("/api/v1/market/orderbook/level2_100", 100);
  ExpectBestPrices(exchangePublic.queryOrderBook(market, 50), 50);
}

TEST_F(KucoinPublicOrderBookTest, LessLinesThanDepth) {
  setResponse("/api/v1/market/orderbook/level2_20", 3);
  ExpectBestPrices(exchangePublic.queryOrderBook(market), 3);
}

}  // namespace cct::api
