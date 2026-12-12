#include "coincentercommands.hpp"

#include <gtest/gtest.h>

#include <span>

#include "cct_exception.hpp"
#include "coincentercommand.hpp"
#include "coincentercommandtype.hpp"
#include "coincenteroptions.hpp"

namespace cct {

TEST(CoincenterCommandsTest, AutoTrade) {
  for (const bool isSimulation : {false, true}) {
    CoincenterCmdLineOptions cmdLineOptions;
    cmdLineOptions.autoTrade = "auto-trade.json";
    cmdLineOptions.isSimulation = isSimulation;

    const CoincenterCommands coincenterCommands(std::span<const CoincenterCmdLineOptions>(&cmdLineOptions, 1U));

    ASSERT_EQ(coincenterCommands.commands().size(), 1U);

    const CoincenterCommand& command = coincenterCommands.commands().front();
    EXPECT_EQ(command.type(), CoincenterCommandType::AutoTrade);
    EXPECT_EQ(command.getJsonConfigFile(), "auto-trade.json");
    EXPECT_EQ(command.isSimulation(), isSimulation);
  }
}

TEST(CoincenterCommandsTest, SimulationIsOnlyForAutoTrade) {
  EXPECT_THROW(CoincenterCommand(CoincenterCommandType::Balance).setSimulation(true), exception);
}

}  // namespace cct
