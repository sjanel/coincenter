#include <gtest/gtest.h>

#include "coincenterinfo.hpp"
#include "commonapi.hpp"
#include "default-data-dir.hpp"
#include "fiatconverter.hpp"
#include "file.hpp"
#include "general-config.hpp"
#include "krakenpublicapi.hpp"
#include "loadconfiguration.hpp"
#include "logginginfo.hpp"
#include "market.hpp"
#include "marketorderbook.hpp"
#include "monetaryamount.hpp"
#include "monitoringinfo.hpp"
#include "public-trade-vector.hpp"
#include "reader.hpp"
#include "runmodes.hpp"
#include "timedef.hpp"
#include "tradeside.hpp"

namespace cct::api {

/// Kraken is asked for pair 'XBTEUR' but answers with key 'XXBTZEUR', whereas the key is the same for 'SOLEUR'.
class KrakenPublicPairsTest : public ::testing::Test {
 protected:
  void SetUp() override {
    exchangePublic._httpClient.setOverridenQueryResponses({
        {"/public/Assets",
         R"({"error":[],"result":{"XXBT":{"altname":"XBT"},"ZEUR":{"altname":"EUR"},"SOL":{"altname":"SOL"},"ADA":{"altname":"ADA"}}})"},
        {"/public/AssetPairs",
         R"({"error":[],"result":{"XXBTZEUR":{"base":"XXBT","quote":"ZEUR","ordermin":"0.0001","lot_decimals":8,"pair_decimals":1},"SOLEUR":{"base":"SOL","quote":"ZEUR","ordermin":"0.02","lot_decimals":8,"pair_decimals":2},"ADAEUR":{"base":"ADA","quote":"ZEUR","ordermin":"1","lot_decimals":8,"pair_decimals":2}}})"},
        {"/public/Depth?pair=XBTEUR&count=10",
         R"({"error":[],"result":{"XXBTZEUR":{"asks":[["44655.30000","0.345",1797093952]],"bids":[["44655.00000","0.046",1797093951]]}}})"},
        {"/public/Depth?pair=SOLEUR&count=10",
         R"({"error":[],"result":{"SOLEUR":{"asks":[["53.79000","177.988",1797093951]],"bids":[["53.78000","44.514",1797093951]]}}})"},
        {"/public/Depth?pair=ADAEUR&count=10", R"({"error":[],"result":{}})"},
        {"/public/Ticker?pair=XBTEUR",
         R"({"error":[],"result":{"XXBTZEUR":{"a":["44653.70000","1","1.000"],"b":["44653.60000","1","1.000"],"c":["44655.50000","0.00207673"],"v":["280.64566443","427.52958959"]}}})"},
        {"/public/Ticker?pair=SOLEUR",
         R"({"error":[],"result":{"SOLEUR":{"a":["53.79000","178","178.000"],"b":["53.78000","45","45.000"],"c":["53.78000","0.52063964"],"v":["45104.75342526","80800.99487032"]}}})"},
        {"/public/Ticker?pair=ADAEUR", R"({"error":[],"result":{}})"},
        {"/public/Trades?pair=XBTEUR&count=2",
         R"({"error":[],"result":{"XXBTZEUR":[["44646.70000","0.00121515",1797093912.9589958,"s","m","",111683239],["44655.50000","0.00207673",1797093924.119775,"b","m","",111683240]],"last":"1797093924119774954"}})"},
        {"/public/Trades?pair=SOLEUR&count=2",
         R"({"error":[],"result":{"SOLEUR":[["53.80000","10.52511264",1797093940.3912027,"b","m","",15820401]],"last":"1797093950627772862"}})"},
        {"/public/Trades?pair=ADAEUR&count=2", R"({"error":[],"result":{"last":"1797093950627772862"}})"},
    });
  }

  LoadConfiguration loadConfig{kDefaultDataDir, LoadConfiguration::ExchangeConfigFileType::kTest};
  // Needed to translate Kraken currency codes ('XXBT', 'XBT', 'ZEUR'...) into standard ones
  File currencyAcronymsFile{kDefaultDataDir, File::Type::kStatic, "currencyacronymtranslator.json",
                            File::IfError::kThrow};
  CoincenterInfo coincenterInfo{settings::RunMode::kQueryResponseOverriden,
                                loadConfig,
                                schema::GeneralConfig(),
                                LoggingInfo(),
                                MonitoringInfo(),
                                currencyAcronymsFile};
  // max to avoid real Fiat converter queries
  FiatConverter fiatConverter{coincenterInfo, Duration::max(), Reader(), Reader()};
  CommonAPI commonAPI{coincenterInfo, Duration::max()};
  KrakenPublic exchangePublic{coincenterInfo, fiatConverter, commonAPI};
};

TEST_F(KrakenPublicPairsTest, OrderBook) {
  const MarketOrderBook btcOrderBook = exchangePublic.queryOrderBook(Market("BTC", "EUR"), 10);
  ASSERT_TRUE(btcOrderBook.isValid());
  EXPECT_EQ(btcOrderBook.highestBidPrice(), MonetaryAmount("44655EUR"));
  EXPECT_EQ(btcOrderBook.lowestAskPrice(), MonetaryAmount("44655.3EUR"));

  const MarketOrderBook solOrderBook = exchangePublic.queryOrderBook(Market("SOL", "EUR"), 10);
  ASSERT_TRUE(solOrderBook.isValid());
  EXPECT_EQ(solOrderBook.highestBidPrice(), MonetaryAmount("53.78EUR"));

  EXPECT_TRUE(exchangePublic.queryOrderBook(Market("ADA", "EUR"), 10).empty());
}

TEST_F(KrakenPublicPairsTest, Ticker) {
  EXPECT_EQ(exchangePublic.queryLast24hVolume(Market("BTC", "EUR")), MonetaryAmount("427.52958959BTC"));
  EXPECT_EQ(exchangePublic.queryLastPrice(Market("BTC", "EUR")), MonetaryAmount("44655.5EUR"));

  EXPECT_EQ(exchangePublic.queryLast24hVolume(Market("SOL", "EUR")), MonetaryAmount("80800.99487032SOL"));
  EXPECT_EQ(exchangePublic.queryLastPrice(Market("SOL", "EUR")), MonetaryAmount("53.78EUR"));

  EXPECT_EQ(exchangePublic.queryLastPrice(Market("ADA", "EUR")), MonetaryAmount("0EUR"));
}

TEST_F(KrakenPublicPairsTest, LastTrades) {
  const PublicTradeVector btcTrades = exchangePublic.queryLastTrades(Market("BTC", "EUR"), 2);
  ASSERT_EQ(btcTrades.size(), 2U);
  EXPECT_EQ(btcTrades.front().side(), TradeSide::sell);
  EXPECT_EQ(btcTrades.front().price(), MonetaryAmount("44646.7EUR"));
  EXPECT_EQ(btcTrades.back().side(), TradeSide::buy);
  EXPECT_EQ(btcTrades.back().amount(), MonetaryAmount("0.00207673BTC"));

  EXPECT_EQ(exchangePublic.queryLastTrades(Market("SOL", "EUR"), 2).size(), 1U);
  EXPECT_TRUE(exchangePublic.queryLastTrades(Market("ADA", "EUR"), 2).empty());
}

}  // namespace cct::api
