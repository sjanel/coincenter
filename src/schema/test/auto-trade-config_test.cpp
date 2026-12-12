#include "auto-trade-config.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <string_view>

#include "cct_exception.hpp"
#include "cct_invalid_argument_exception.hpp"
#include "cct_json.hpp"
#include "cct_string.hpp"
#include "cct_vector.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "read-json.hpp"
#include "tradedefinitions.hpp"

namespace cct::schema {

TEST(AutoTradeConfigTest, StopCriteriaValueParse) {
  EXPECT_EQ(AutoTradeStopCriteriaValue("80%").maxEvolutionPercentage(), 80);
  EXPECT_EQ(AutoTradeStopCriteriaValue("-30%").maxEvolutionPercentage(), -30);
  EXPECT_EQ(AutoTradeStopCriteriaValue("4h").duration(), std::chrono::hours(4));
}

TEST(AutoTradeConfigTest, StopCriteriaRoundTrip) {
  vector<AutoTradeStopCriterion> stopCriteria;

  static constexpr std::string_view kJson =
      R"([{"type":"duration","value":"4h"},{"type":"protectLoss","value":"-30%"},{"type":"secureProfit","value":"80%"}])";

  // NOLINTNEXTLINE(readability-implicit-bool-conversion)
  auto ec = json::read<json::opts_ex{{}, /*raw_string*/ true}>(stopCriteria, kJson);

  ASSERT_FALSE(ec);
  ASSERT_EQ(stopCriteria.size(), 3U);
  EXPECT_EQ(stopCriteria[1].value.maxEvolutionPercentage(), -30);

  string str;

  // NOLINTNEXTLINE(readability-implicit-bool-conversion)
  ec = json::write<json::opts_ex{{}, /*raw_string*/ true}>(stopCriteria, str);

  ASSERT_FALSE(ec);

  EXPECT_EQ(str, kJson);
}

TEST(AutoTradeConfigTest, StartAmountAbsolute) {
  for (const std::string_view startAmountStr : {"0.5BTC", "0.5 BTC", "0.5btc"}) {
    const AutoTradeStartAmount startAmount(startAmountStr);

    EXPECT_FALSE(startAmount.isPercentage());
    EXPECT_EQ(startAmount.amount(), MonetaryAmount("0.5BTC"));
  }
  EXPECT_EQ(AutoTradeStartAmount("0EUR").amount(), MonetaryAmount(0, "EUR"));
}

TEST(AutoTradeConfigTest, StartAmountPercentage) {
  const AutoTradeStartAmount startAmount("50%EUR");

  EXPECT_TRUE(startAmount.isPercentage());
  // The percent sign should not be part of the currency
  EXPECT_EQ(startAmount.amount(), MonetaryAmount("50EUR"));

  EXPECT_EQ(AutoTradeStartAmount("33.33%usdt").amount(), MonetaryAmount("33.33USDT"));
  EXPECT_EQ(AutoTradeStartAmount("100%USDT").amount(), MonetaryAmount("100USDT"));
}

TEST(AutoTradeConfigTest, InvalidStartAmount) {
  EXPECT_THROW(AutoTradeStartAmount("100.01%EUR"), invalid_argument);
  EXPECT_THROW(AutoTradeStartAmount("-50%EUR"), invalid_argument);
  EXPECT_THROW(AutoTradeStartAmount("-50EUR"), invalid_argument);
  EXPECT_THROW(AutoTradeStartAmount("EUR"), invalid_argument);
}

TEST(AutoTradeConfigTest, StartAmountsFromJson) {
  static constexpr std::string_view kJson =
      R"({"kraken":{"BTC-EUR":{"accounts":["user1"],"baseStartAmount":"0.5BTC","quoteStartAmount":"50%EUR"}}})";

  AutoTradeConfig autoTradeConfig;
  ReadExactJsonOrThrow(kJson, autoTradeConfig);

  ASSERT_EQ(autoTradeConfig.size(), 1U);

  const AutoTradeMarketConfig& marketConfig = autoTradeConfig.front().second.at(Market("BTC", "EUR"));

  EXPECT_FALSE(marketConfig.baseStartAmount.isPercentage());
  EXPECT_EQ(marketConfig.baseStartAmount.amount(), MonetaryAmount("0.5BTC"));
  EXPECT_TRUE(marketConfig.quoteStartAmount.isPercentage());
  EXPECT_EQ(marketConfig.quoteStartAmount.amount(), MonetaryAmount("50EUR"));
}

TEST(AutoTradeConfigTest, InvalidStartAmountFromJsonThrows) {
  AutoTradeConfig autoTradeConfig;

  EXPECT_THROW(ReadExactJsonOrThrow(R"({"kraken":{"BTC-EUR":{"quoteStartAmount":"150%EUR"}}})", autoTradeConfig),
               exception);
}

TEST(AutoTradeConfigTest, StopCriteriaValueType) {
  EXPECT_FALSE(AutoTradeStopCriteriaValue("80%").isDuration());
  EXPECT_TRUE(AutoTradeStopCriteriaValue("4h").isDuration());
}

TEST(AutoTradeConfigTest, InvalidStopCriterionFromJsonThrows) {
  for (const std::string_view json :
       {R"({"kraken":{"BTC-EUR":{"stopCriteria":[{"type":"protectLoss","value":"abc"}]}}})",
        R"({"kraken":{"BTC-EUR":{"stopCriteria":[{"type":"unknown","value":"4h"}]}}})"}) {
    AutoTradeConfig autoTradeConfig;

    EXPECT_THROW(ReadExactJsonOrThrow(json, autoTradeConfig), exception) << json;
  }
}

TEST(AutoTradeConfigTest, TradeMode) {
  static constexpr std::string_view kJson =
      R"({"kraken":{"BTC-EUR":{},"ETH-EUR":{"tradeMode":"simulation"},"XRP-EUR":{"tradeMode":"real"}}})";

  AutoTradeConfig autoTradeConfig;
  ReadExactJsonOrThrow(kJson, autoTradeConfig);

  ASSERT_EQ(autoTradeConfig.size(), 1U);
  const AutoTradeExchangeConfig& exchangeConfig = autoTradeConfig.front().second;

  // Real orders should never be placed unless it is explicitly requested
  EXPECT_EQ(exchangeConfig.at(Market("BTC", "EUR")).tradeMode, TradeMode::simulation);
  EXPECT_EQ(exchangeConfig.at(Market("ETH", "EUR")).tradeMode, TradeMode::simulation);
  EXPECT_EQ(exchangeConfig.at(Market("XRP", "EUR")).tradeMode, TradeMode::real);

  EXPECT_THROW(ReadExactJsonOrThrow(R"({"kraken":{"BTC-EUR":{"tradeMode":"Real"}}})", autoTradeConfig), exception);
}

}  // namespace cct::schema
