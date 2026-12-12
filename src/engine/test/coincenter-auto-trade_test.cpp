#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <map>
#include <string>
#include <thread>
#include <utility>

#include "apioutputtype.hpp"
#include "auto-trade-config.hpp"
#include "auto-trade-options.hpp"
#include "cct_exception.hpp"
#include "cct_string.hpp"
#include "closed-order.hpp"
#include "coincenter-commands-processor.hpp"
#include "coincenter.hpp"
#include "coincentercommands.hpp"
#include "coincenterinfo.hpp"
#include "coincenteroptions.hpp"
#include "default-data-dir.hpp"
#include "exchange-name-enum.hpp"
#include "exchange-names.hpp"
#include "exchange.hpp"
#include "exchangepublicapi.hpp"
#include "exchangesecretsinfo.hpp"
#include "general-config.hpp"
#include "kucoinpublicapi.hpp"
#include "market-trading-global-result.hpp"
#include "market-trading-result.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "queryresulttypes.hpp"
#include "runmodes.hpp"
#include "signal-handler.hpp"
#include "timedef.hpp"
#include "tradedefinitions.hpp"
#include "tradeside.hpp"

namespace cct {

namespace api {
class KucoinPublicAutoTradeTest {
 public:
  static void SetOverridenQueryResponses(ExchangePublic& exchangePublic,
                                         const std::map<string, string>& queryResponses) {
    dynamic_cast<KucoinPublic&>(exchangePublic)._httpClient.setOverridenQueryResponses(queryResponses);
  }
};
}  // namespace api

// In this run mode, no external call is made, and all queries throw an exception as no response is provided.
class CoincenterAutoTradeTest : public ::testing::Test {
 protected:
  CoincenterAutoTradeTest() {
    marketConfig.accounts.emplace_back("user1");
    marketConfig.algorithmName = "buy-and-hold";
    marketConfig.repeatTime.duration = std::chrono::milliseconds(1);
    marketConfig.baseStartAmount = schema::AutoTradeStartAmount("0BTC");
    marketConfig.quoteStartAmount = schema::AutoTradeStartAmount("1000USDT");
  }

  [[nodiscard]] AutoTradeOptions createAutoTradeOptions(std::initializer_list<ExchangeNameEnum> exchanges) const {
    schema::AutoTradeConfig autoTradeConfig;
    for (const ExchangeNameEnum exchangeNameEnum : exchanges) {
      autoTradeConfig.emplace_back(exchangeNameEnum, schema::AutoTradeExchangeConfig{{market, marketConfig}});
    }
    return AutoTradeOptions(std::move(autoTradeConfig));
  }

  CoincenterInfo coincenterInfo{settings::RunMode::kQueryResponseOverriden,
                                LoadConfiguration(kDefaultDataDir, LoadConfiguration::ExchangeConfigFileType::kTest)};
  Coincenter coincenter{coincenterInfo, ExchangeSecretsInfo(ExchangeNames{})};
  Market market{"BTC", "USDT"};
  schema::AutoTradeMarketConfig marketConfig;
};

// Auto trade should not start with a wrong amount if it's unable to compute it.
TEST_F(CoincenterAutoTradeTest, PercentageStartAmountOfUnknownAccountThrows) {
  marketConfig.quoteStartAmount = schema::AutoTradeStartAmount("50%USDT");

  EXPECT_THROW((void)coincenter.autoTrade(createAutoTradeOptions({ExchangeNameEnum::binance})), exception);
}

// All markets end, so does the command.
TEST_F(CoincenterAutoTradeTest, EndsWithResultsWhenDurationIsReached) {
  static constexpr std::chrono::milliseconds kDuration{30};

  marketConfig.stopCriteria.push_back(
      {schema::AutoTradeStopCriteriaType::duration, schema::AutoTradeStopCriteriaValue("30ms")});

  const AutoTradeOptions autoTradeOptions =
      createAutoTradeOptions({ExchangeNameEnum::binance, ExchangeNameEnum::kucoin});

  const TimePoint startTime = Clock::now();
  const AutoTradeResults results = coincenter.autoTrade(autoTradeOptions);

  EXPECT_FALSE(IsStopRequested());
  EXPECT_GE(Clock::now() - startTime, kDuration);

  ASSERT_EQ(results.size(), 1U);
  EXPECT_EQ(results.begin()->first, "buy-and-hold");

  const auto& marketResults = results.begin()->second;
  ASSERT_EQ(marketResults.size(), 2U);
  for (const MarketTradingGlobalResultPerExchange& marketResult : marketResults) {
    ASSERT_EQ(marketResult.size(), 1U);
    const auto& [pExchange, globalResult] = marketResult.front();

    EXPECT_TRUE(pExchange->exchangeNameEnum() == ExchangeNameEnum::binance ||
                pExchange->exchangeNameEnum() == ExchangeNameEnum::kucoin);
    EXPECT_EQ(globalResult.result.market(), market);
    EXPECT_EQ(globalResult.result.startQuoteAmount(), MonetaryAmount("1000USDT"));
    EXPECT_EQ(globalResult.result.quoteAmountDelta(), MonetaryAmount("0USDT"));
    EXPECT_TRUE(globalResult.result.matchedOrders().empty());
  }
}

// The position should not be left half closed if the maximum duration is reached in the meantime.
TEST_F(CoincenterAutoTradeTest, PositionIsEntirelyClosedEvenIfDurationIsReached) {
  static constexpr std::chrono::milliseconds kDuration{100};
  static constexpr int kMinNbClosingOrders = 200;

  // Order books are cached during 1 second by default, which would make this test too long
  const std::filesystem::path dataDir = std::filesystem::temp_directory_path() / "coincenter-auto-trade_test";
  const std::string dataDirStr = dataDir.string();
  std::filesystem::create_directories(dataDir / "static");
  std::ofstream(dataDir / "static" / "exchangeconfig.json")
      << R"({"query":{"default":{"updateFrequency":{"currencies":"8h","markets":"8h","withdrawalFees":"4d",)"
         R"("allOrderBooks":"3s","orderBook":"1ms","tradedVolume":"1h","lastPrice":"1s","depositWallet":"1min",)"
         R"("currencyInfo":"4d"}}}})";

  const CoincenterInfo fastCoincenterInfo{
      settings::RunMode::kQueryResponseOverriden,
      LoadConfiguration(dataDirStr, LoadConfiguration::ExchangeConfigFileType::kProd)};
  Coincenter fastCoincenter{fastCoincenterInfo, ExchangeSecretsInfo(ExchangeNames{})};

  std::filesystem::remove_all(dataDir);

  // Everything is bought at 100 and can only be sold at 50, 0.04 BTC by 0.04 BTC
  const auto exchanges = fastCoincenter.exchangePool().exchanges();
  const auto exchangeIt = std::ranges::find(exchanges, ExchangeNameEnum::kucoin, &Exchange::exchangeNameEnum);
  ASSERT_NE(exchangeIt, exchanges.end());
  api::KucoinPublicAutoTradeTest::SetOverridenQueryResponses(
      exchangeIt->apiPublic(),
      {{"/api/v2/symbols",
        R"({"code":"200000","data":[{"baseCurrency":"BTC","quoteCurrency":"USDT","baseMinSize":"0.00001","quoteMinSize":"0.1","baseMaxSize":"10000","quoteMaxSize":"99999999","baseIncrement":"0.00000001","priceIncrement":"0.1","feeCurrency":"USDT","enableTrading":true}]})"},
       {"/api/v1/market/orderbook/level2_20?symbol=BTC-USDT",
        R"({"code":"200000","data":{"time":1797029708269,"sequence":"1","bids":[["50","0.04"]],"asks":[["100","20"]]}})"},
       {"/api/v1/market/histories?symbol=BTC-USDT", R"({"code":"200000","data":[]})"}});

  marketConfig.stopCriteria.push_back(
      {schema::AutoTradeStopCriteriaType::duration, schema::AutoTradeStopCriteriaValue("100ms")});
  marketConfig.stopCriteria.push_back(
      {schema::AutoTradeStopCriteriaType::protectLoss, schema::AutoTradeStopCriteriaValue("-30%")});

  const TimePoint startTime = Clock::now();
  const AutoTradeResults results = fastCoincenter.autoTrade(createAutoTradeOptions({ExchangeNameEnum::kucoin}));

  EXPECT_GT(Clock::now() - startTime, kDuration);

  ASSERT_EQ(results.size(), 1U);
  ASSERT_EQ(results.begin()->second.size(), 1U);

  MonetaryAmount boughtVolume(0, market.base());
  MonetaryAmount soldVolume(0, market.base());
  int nbClosingOrders = 0;
  for (const ClosedOrder& closedOrder : results.begin()->second.front().front().second.result.matchedOrders()) {
    if (closedOrder.side() == TradeSide::buy) {
      boughtVolume += closedOrder.matchedVolume();
    } else {
      soldVolume += closedOrder.matchedVolume();
      ++nbClosingOrders;
    }
  }

  EXPECT_GT(boughtVolume, MonetaryAmount("9BTC"));
  EXPECT_EQ(soldVolume, boughtVolume);
  EXPECT_GT(nbClosingOrders, kMinNbClosingOrders);
}

TEST_F(CoincenterAutoTradeTest, EndsIfAlgorithmIsUnknown) {
  marketConfig.algorithmName = "unknown-algorithm";

  EXPECT_TRUE(coincenter.autoTrade(createAutoTradeOptions({ExchangeNameEnum::binance})).empty());
}

TEST_F(CoincenterAutoTradeTest, RealTradeModeWithoutKeyThrows) {
  marketConfig.tradeMode = TradeMode::real;

  EXPECT_THROW((void)coincenter.autoTrade(createAutoTradeOptions({ExchangeNameEnum::binance})), exception);
}

// Otherwise the loss would not be limited by the stop criteria anymore.
TEST_F(CoincenterAutoTradeTest, RepeatsAndNextCommandsAreIgnored) {
  const std::filesystem::path configPath =
      std::filesystem::temp_directory_path() / "coincenter-auto-trade-repeat_test.json";
  std::ofstream(configPath) << R"({"binance":{"BTC-USDT":{
    "algorithmName":"buy-and-hold","repeatTime":"1ms","baseStartAmount":"0BTC","quoteStartAmount":"1000USDT",
    "stopCriteria":[{"type":"duration","value":"10ms"}]}}})";
  const std::string configPathStr = configPath.string();

  CoincenterCmdLineOptions autoTradeOptions;
  autoTradeOptions.autoTrade = configPathStr;
  autoTradeOptions.repeats = 3;

  // This command would throw as all queries fail
  CoincenterCmdLineOptions nextOptions;
  nextOptions.repeats = 3;
  nextOptions.orderbook = "BTC-USDT,binance";

  const CoincenterCmdLineOptions options[]{autoTradeOptions, nextOptions};
  const CoincenterCommands commands(options);
  ASSERT_EQ(commands.commands().size(), 2U);
  ASSERT_EQ(commands.repeats(), 3);

  // There is no output logger in the tests
  schema::GeneralConfig generalConfig;
  generalConfig.apiOutputType = ApiOutputType::off;

  const CoincenterInfo silentCoincenterInfo{
      settings::RunMode::kQueryResponseOverriden,
      LoadConfiguration(kDefaultDataDir, LoadConfiguration::ExchangeConfigFileType::kTest), std::move(generalConfig)};
  Coincenter silentCoincenter{silentCoincenterInfo, ExchangeSecretsInfo(ExchangeNames{})};

  EXPECT_EQ(CoincenterCommandsProcessor(silentCoincenter).process(commands), 1);

  std::filesystem::remove(configPath);
}

// Should be the last test as the stop signal cannot be reset.
// Auto trade should keep running (with the state of its market trader engines) until it is asked to stop.
TEST_F(CoincenterAutoTradeTest, ExceptionsInQueriesDoNotStopAutoTrade) {
  const AutoTradeOptions autoTradeOptions =
      createAutoTradeOptions({ExchangeNameEnum::binance, ExchangeNameEnum::kucoin});

  ASSERT_FALSE(IsStopRequested());

  const std::jthread stopper([] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    std::raise(SIGINT);
  });

  AutoTradeResults results;
  EXPECT_NO_THROW(results = coincenter.autoTrade(autoTradeOptions));
  EXPECT_TRUE(IsStopRequested());

  ASSERT_EQ(results.size(), 1U);
  EXPECT_EQ(results.begin()->second.size(), 2U);
}

}  // namespace cct
