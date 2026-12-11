#include <gtest/gtest.h>

#include <chrono>
#include <csignal>
#include <thread>
#include <utility>

#include "auto-trade-config.hpp"
#include "auto-trade-options.hpp"
#include "coincenter.hpp"
#include "coincenterinfo.hpp"
#include "default-data-dir.hpp"
#include "exchange-name-enum.hpp"
#include "exchange-names.hpp"
#include "exchangesecretsinfo.hpp"
#include "market.hpp"
#include "monetaryamount.hpp"
#include "runmodes.hpp"
#include "signal-handler.hpp"

namespace cct {

// In this run mode, no external call is made, and all queries throw an exception as no response is provided.
// Auto trade should keep running (with the state of its market trader engines) until it is asked to stop.
TEST(CoincenterAutoTradeTest, ExceptionsInQueriesDoNotStopAutoTrade) {
  const CoincenterInfo coincenterInfo(
      settings::RunMode::kQueryResponseOverriden,
      LoadConfiguration(kDefaultDataDir, LoadConfiguration::ExchangeConfigFileType::kTest));
  Coincenter coincenter(coincenterInfo, ExchangeSecretsInfo(ExchangeNames{}));

  schema::AutoTradeMarketConfig marketConfig;
  marketConfig.accounts.emplace_back("user1");
  marketConfig.algorithmName = "buy-and-hold";
  marketConfig.repeatTime.duration = std::chrono::milliseconds(1);
  marketConfig.baseStartAmount = MonetaryAmount("0BTC");
  marketConfig.quoteStartAmount = MonetaryAmount("1000USDT");

  schema::AutoTradeConfig autoTradeConfig;
  for (const ExchangeNameEnum exchangeNameEnum : {ExchangeNameEnum::binance, ExchangeNameEnum::kucoin}) {
    autoTradeConfig.emplace_back(exchangeNameEnum,
                                 schema::AutoTradeExchangeConfig{{Market("BTC", "USDT"), marketConfig}});
  }
  const AutoTradeOptions autoTradeOptions(std::move(autoTradeConfig));

  ASSERT_FALSE(IsStopRequested());

  const std::jthread stopper([] {
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    std::raise(SIGINT);
  });

  EXPECT_NO_THROW(coincenter.autoTrade(autoTradeOptions));
  EXPECT_TRUE(IsStopRequested());
}

}  // namespace cct
