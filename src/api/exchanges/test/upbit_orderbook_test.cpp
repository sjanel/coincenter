#include <gtest/gtest.h>

#include <iterator>
#include <map>
#include <string>
#include <string_view>
#include <utility>

#include "cct_format.hpp"
#include "cct_string.hpp"
#include "coincenterinfo.hpp"
#include "commonapi.hpp"
#include "default-data-dir.hpp"
#include "exchangepublicapitypes.hpp"
#include "fiatconverter.hpp"
#include "loadconfiguration.hpp"
#include "market.hpp"
#include "runmodes.hpp"
#include "timedef.hpp"
#include "upbitpublicapi.hpp"

namespace cct::api {

class UpbitPublicOrderBookTest : public ::testing::Test {
 protected:
  void setResponses(int nbMarkets, bool emptyLastBatch = false, bool incompleteBooks = false) {
    MarketSet markets;
    string marketsJson = "[";
    for (int i = 0; i < nbMarkets; ++i) {
      const std::string marketStr = format("C{:03}-KRW", i);
      markets.emplace(marketStr);
      if (i != 0) {
        marketsJson.push_back(',');
      }
      cct::format_to(std::back_inserter(marketsJson), R"({{"market":"KRW-C{:03}","market_warning":"NONE"}})", i);
    }
    marketsJson.push_back(']');

    std::map<string, string> responses{{"/v1/market/all?isDetails=true", marketsJson}};
    string batchMarkets;
    string batchResponse = "[";
    int pos = 0;
    for (Market market : markets) {
      if (!batchMarkets.empty()) {
        batchMarkets.push_back(',');
        batchResponse.push_back(',');
      }
      const string marketStr = UpbitPublic::ReverseMarketStr(market);
      batchMarkets.append(marketStr);
      cct::format_to(std::back_inserter(batchResponse), R"({{"market":"{}","orderbook_units":[)",
                     std::string_view(marketStr));
      if (!incompleteBooks || pos != 0) {
        cct::format_to(std::back_inserter(batchResponse),
                       R"({{"ask_price":2,"bid_price":1,"ask_size":{},"bid_size":1}})",
                       incompleteBooks && pos == 1 ? 0 : 1);
      }
      batchResponse.append("]}");
      ++pos;
      if (pos % 200 == 0 || pos == nbMarkets) {
        batchResponse.push_back(']');
        string path = "/v1/orderbook?markets=";
        path.append(batchMarkets);
        responses.emplace(std::move(path), emptyLastBatch && pos == nbMarkets ? "[]" : batchResponse);
        batchMarkets.clear();
        batchResponse = "[";
      }
    }
    exchangePublic._httpClient.setOverridenQueryResponses(responses);
  }

  LoadConfiguration loadConfig{kDefaultDataDir, LoadConfiguration::ExchangeConfigFileType::kTest};
  CoincenterInfo coincenterInfo{settings::RunMode::kQueryResponseOverriden, loadConfig};
  FiatConverter fiatConverter{coincenterInfo, Duration::max(), Reader(), Reader()};
  CommonAPI commonAPI{coincenterInfo, Duration::max()};
  UpbitPublic exchangePublic{coincenterInfo, fiatConverter, commonAPI};
};

TEST_F(UpbitPublicOrderBookTest, EmptyMarkets) {
  setResponses(0);
  EXPECT_TRUE(exchangePublic.queryAllApproximatedOrderBooks(1).empty());
}

TEST_F(UpbitPublicOrderBookTest, ExactBatchAndAdditionalMarket) {
  setResponses(401);
  MarketOrderBookMap orderBooks = exchangePublic.queryAllApproximatedOrderBooks(1);
  EXPECT_EQ(orderBooks.size(), 401);
  EXPECT_TRUE(orderBooks.contains(Market("C000-KRW")));
  EXPECT_TRUE(orderBooks.contains(Market("C199-KRW")));
  EXPECT_TRUE(orderBooks.contains(Market("C200-KRW")));
  EXPECT_TRUE(orderBooks.contains(Market("C399-KRW")));
  EXPECT_TRUE(orderBooks.contains(Market("C400-KRW")));
  EXPECT_EQ(exchangePublic.queryAllPrices().size(), 401);
}

TEST_F(UpbitPublicOrderBookTest, ExactBatch) {
  setResponses(200);
  EXPECT_EQ(exchangePublic.queryAllApproximatedOrderBooks(1).size(), 200);
}

TEST_F(UpbitPublicOrderBookTest, EmptyBatchDoesNotReturnPartialResults) {
  setResponses(201, true);
  EXPECT_TRUE(exchangePublic.queryAllApproximatedOrderBooks(1).empty());
}

TEST_F(UpbitPublicOrderBookTest, DiscardsBooksWithoutBothSides) {
  setResponses(3, false, true);
  MarketOrderBookMap orderBooks = exchangePublic.queryAllApproximatedOrderBooks(1);
  ASSERT_EQ(orderBooks.size(), 1);
  EXPECT_TRUE(orderBooks.contains(Market("C002-KRW")));
  EXPECT_EQ(exchangePublic.queryAllPrices().size(), 1);
}

}  // namespace cct::api
