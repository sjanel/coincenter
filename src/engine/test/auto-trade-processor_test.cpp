#include "auto-trade-processor.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <initializer_list>
#include <memory>
#include <string_view>
#include <utility>

#include "apikey.hpp"
#include "auto-trade-config.hpp"
#include "auto-trade-options.hpp"
#include "balanceportfolio.hpp"
#include "cct_exception.hpp"
#include "default-data-dir.hpp"
#include "exchange-name-enum.hpp"
#include "exchange-names.hpp"
#include "exchange.hpp"
#include "exchangedata_test.hpp"
#include "exchangeprivateapi_mock.hpp"
#include "exchangepublicapi_mock.hpp"
#include "file.hpp"
#include "market-trader-engine-state.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "queryresulttypes.hpp"
#include "read-json.hpp"
#include "timedef.hpp"

namespace cct {

namespace {

constexpr Market kFastMarket{"BTC", "EUR"};
constexpr Market kSlowMarket{"ETH", "EUR"};

schema::AutoTradeMarketConfig CreateMarketConfig(Duration repeatTime) {
  schema::AutoTradeMarketConfig marketConfig;
  marketConfig.accounts.emplace_back("user1");
  marketConfig.repeatTime.duration = repeatTime;
  return marketConfig;
}

AutoTradeOptions CreateAutoTradeOptions(std::string_view json) {
  schema::AutoTradeConfig autoTradeConfig;
  ReadExactJsonOrThrow(json, autoTradeConfig);
  return AutoTradeOptions(std::move(autoTradeConfig));
}

}  // namespace

// All markets of an exchange are queried one by one, but a market with a large repeat time should not delay the others.
TEST(AutoTradeProcessorTest, SlowMarketDoesNotStarveFastOne) {
  static constexpr std::chrono::milliseconds kFastRepeatTime{5};
  static constexpr std::chrono::seconds kSlowRepeatTime{3};
  static constexpr int kNbFastTurns = 10;

  schema::AutoTradeConfig autoTradeConfig;
  autoTradeConfig.emplace_back(ExchangeNameEnum::kraken,
                               schema::AutoTradeExchangeConfig{{kFastMarket, CreateMarketConfig(kFastRepeatTime)},
                                                               {kSlowMarket, CreateMarketConfig(kSlowRepeatTime)}});
  const AutoTradeOptions autoTradeOptions(std::move(autoTradeConfig));

  AutoTradeProcessor autoTradeProcessor(autoTradeOptions);

  const TimePoint startTime = Clock::now();

  int nbFastTurns = 0;
  int nbSlowTurns = 0;
  while (nbFastTurns < kNbFastTurns && Clock::now() < startTime + kSlowRepeatTime) {
    const AutoTradeProcessor::SelectedMarketVector selectedMarkets = autoTradeProcessor.computeSelectedMarkets();
    ASSERT_EQ(selectedMarkets.size(), 1U);
    if (selectedMarkets.front().market == kFastMarket) {
      ++nbFastTurns;
    } else {
      ++nbSlowTurns;
    }
  }

  EXPECT_EQ(nbFastTurns, kNbFastTurns);
  EXPECT_EQ(nbSlowTurns, 1);
  EXPECT_GE(Clock::now() - startTime, (kNbFastTurns - 1) * kFastRepeatTime);
}

// Fast market is always ready to be queried here
TEST(AutoTradeProcessorTest, FastMarketDoesNotStarveSlowOne) {
  static constexpr std::chrono::milliseconds kSlowRepeatTime{20};

  schema::AutoTradeConfig autoTradeConfig;
  autoTradeConfig.emplace_back(ExchangeNameEnum::kraken,
                               schema::AutoTradeExchangeConfig{{kFastMarket, CreateMarketConfig(Duration{})},
                                                               {kSlowMarket, CreateMarketConfig(kSlowRepeatTime)}});
  const AutoTradeOptions autoTradeOptions(std::move(autoTradeConfig));

  AutoTradeProcessor autoTradeProcessor(autoTradeOptions);

  int nbSlowTurns = 0;
  const TimePoint endTime = Clock::now() + std::chrono::seconds(5);
  while (nbSlowTurns < 3 && Clock::now() < endTime) {
    const AutoTradeProcessor::SelectedMarketVector selectedMarkets = autoTradeProcessor.computeSelectedMarkets();
    ASSERT_EQ(selectedMarkets.size(), 1U);
    if (selectedMarkets.front().market == kSlowMarket) {
      ++nbSlowTurns;
    }
  }

  EXPECT_EQ(nbSlowTurns, 3);
}

class AutoTradeProcessorStartAmountsTest : public ExchangesBaseTest {
 protected:
  [[nodiscard]] AutoTradeProcessor::ArrayOfMarketTraderEnginesPerMarketMap createEngines(
      const AutoTradeOptions& autoTradeOptions, const BalancePerExchange& balancePerExchange) const {
    return AutoTradeProcessor(autoTradeOptions).createMarketTraderEngines(coincenterInfo, balancePerExchange);
  }

  static void ExpectStartAmounts(const AutoTradeProcessor::ArrayOfMarketTraderEnginesPerMarketMap& engines,
                                 ExchangeNameEnum exchangeNameEnum, Market market, MonetaryAmount startAmountBase,
                                 MonetaryAmount startAmountQuote) {
    const auto& engineMap = engines[static_cast<std::size_t>(exchangeNameEnum)];
    const auto it = engineMap.find(market);
    ASSERT_NE(it, engineMap.end());
    const MarketTraderEngineState& state = it->second.marketTraderEngineState();
    EXPECT_EQ(state.availableBaseAmount(), startAmountBase);
    EXPECT_EQ(state.availableQuoteAmount(), startAmountQuote);
  }

  Exchange createExchange(api::MockExchangePublic& exchangePublic, const api::APIKey& apiKey) const {
    return {coincenterInfo.exchangeConfig(exchangePublic.exchangeNameEnum()), exchangePublic,
            std::make_unique<api::MockExchangePrivate>(exchangePublic, coincenterInfo, apiKey)};
  }

  api::MockExchangePublic krakenPublic{ExchangeNameEnum::kraken, fiatConverter, commonAPI, coincenterInfo};
  api::APIKey user1{"user1", "", "", ""};
  api::APIKey user2{"user2", "", "", ""};
  Exchange krakenUser1{createExchange(krakenPublic, user1)};
  Exchange krakenUser2{createExchange(krakenPublic, user2)};
  Exchange binanceUser1{createExchange(exchangePublic1, user1)};
};

// The example given to users should be valid
TEST_F(AutoTradeProcessorStartAmountsTest, ExampleConfig) {
  const File exampleFile(kDefaultDataDir, File::Type::kStatic, "auto-trade-example.json", File::IfError::kThrow);
  const AutoTradeOptions autoTradeOptions = CreateAutoTradeOptions(exampleFile.readAll());

  EXPECT_TRUE(autoTradeOptions.hasPercentageStartAmounts());

  const ExchangeNames accounts = autoTradeOptions.exchangeNames();
  EXPECT_EQ(accounts.size(), 3U);
  for (const Exchange* pExchange : {&krakenUser1, &krakenUser2, &binanceUser1}) {
    EXPECT_TRUE(std::ranges::contains(accounts, pExchange->createExchangeName()));
  }

  const BalancePerExchange balancePerExchange{
      {&krakenUser1, BalancePortfolio{MonetaryAmount("1000EUR"), MonetaryAmount("3BTC")}},
      {&krakenUser2, BalancePortfolio{MonetaryAmount("500.5EUR")}},
      {&binanceUser1, BalancePortfolio{MonetaryAmount("200USDT"), MonetaryAmount("700EUR")}}};

  const auto engines = createEngines(autoTradeOptions, balancePerExchange);

  // Both accounts are configured for this market
  ExpectStartAmounts(engines, ExchangeNameEnum::kraken, Market("BTC", "EUR"), MonetaryAmount("0.5BTC"),
                     MonetaryAmount("750.25EUR"));
  ExpectStartAmounts(engines, ExchangeNameEnum::kraken, Market("ETH", "EUR"), MonetaryAmount("45ETH"),
                     MonetaryAmount("500EUR"));
  ExpectStartAmounts(engines, ExchangeNameEnum::binance, Market("XRP", "USDT"), MonetaryAmount("50000.56XRP"),
                     MonetaryAmount("200USDT"));
}

TEST_F(AutoTradeProcessorStartAmountsTest, AbsoluteAmountsDoNotNeedBalances) {
  const AutoTradeOptions autoTradeOptions = CreateAutoTradeOptions(
      R"({"kraken":{"BTC-EUR":{"accounts":["user1"],"baseStartAmount":"0.5BTC","quoteStartAmount":"1000EUR"}}})");

  EXPECT_FALSE(autoTradeOptions.hasPercentageStartAmounts());

  ExpectStartAmounts(createEngines(autoTradeOptions, BalancePerExchange{}), ExchangeNameEnum::kraken,
                     Market("BTC", "EUR"), MonetaryAmount("0.5BTC"), MonetaryAmount("1000EUR"));
}

TEST_F(AutoTradeProcessorStartAmountsTest, PercentageOfMissingCurrencyIsZero) {
  const AutoTradeOptions autoTradeOptions = CreateAutoTradeOptions(
      R"({"kraken":{"BTC-EUR":{"accounts":["user1"],"baseStartAmount":"100%BTC","quoteStartAmount":"50%EUR"}}})");

  const BalancePerExchange balancePerExchange{{&krakenUser1, BalancePortfolio{MonetaryAmount("2BTC")}}};

  ExpectStartAmounts(createEngines(autoTradeOptions, balancePerExchange), ExchangeNameEnum::kraken,
                     Market("BTC", "EUR"), MonetaryAmount("2BTC"), MonetaryAmount(0, "EUR"));
}

TEST_F(AutoTradeProcessorStartAmountsTest, PercentageOfUnknownAccountThrows) {
  const AutoTradeOptions autoTradeOptions = CreateAutoTradeOptions(
      R"({"kraken":{"BTC-EUR":{"accounts":["user1","user2"],"baseStartAmount":"1BTC","quoteStartAmount":"50%EUR"}}})");

  // Same key name, but on another exchange
  const BalancePerExchange balancePerExchange{{&krakenUser1, BalancePortfolio{MonetaryAmount("1000EUR")}},
                                              {&binanceUser1, BalancePortfolio{MonetaryAmount("1000EUR")}}};

  EXPECT_THROW((void)createEngines(autoTradeOptions, balancePerExchange), exception);
}

TEST_F(AutoTradeProcessorStartAmountsTest, StartAmountInOtherCurrencyThrows) {
  const BalancePerExchange balancePerExchange{{&krakenUser1, BalancePortfolio{MonetaryAmount("1000USD")}}};

  for (const std::string_view json :
       {R"({"kraken":{"BTC-EUR":{"accounts":["user1"],"baseStartAmount":"1BTC","quoteStartAmount":"50%USD"}}})",
        R"({"kraken":{"BTC-EUR":{"accounts":["user1"],"baseStartAmount":"1ETH","quoteStartAmount":"50EUR"}}})",
        R"({"kraken":{"BTC-EUR":{"accounts":["user1"],"baseStartAmount":"1BTC"}}})"}) {
    EXPECT_THROW((void)createEngines(CreateAutoTradeOptions(json), balancePerExchange), exception) << json;
  }
}

}  // namespace cct
