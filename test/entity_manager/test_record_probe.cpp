#include "entity_manager/em_config.hpp"
#include "entity_manager/perform_scan.hpp"
#include "entity_manager/probe_lexer.hpp"
#include "entity_manager/record_probe.hpp"
#include "entity_manager/system_configuration.hpp"
#include "utils.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using record_probe::Context;
using record_probe::recordPasses;

static Context found(const std::vector<std::string>& names)
{
    return Context{.dbusProbeObjects = {}, .foundNames = names};
}

static nlohmann::json platform(const nlohmann::json& probe)
{
    return {{"Name", "Test Platform"},
            {"Type", "Platform"},
            {"Probe", "TRUE"},
            {"Exposes",
             {{{"Name", "GPU_SMA_0"},
               {"Type", "MCTPUSBDevice"},
               {"Board", "GPU Board 0"},
               {"Probe", probe}}}}};
}

static EMConfig parsedPlatform(const nlohmann::json& probe)
{
    std::optional<EMConfig> config = EMConfig::fromJson(platform(probe));
    if (!config.has_value())
    {
        throw std::invalid_argument("platform did not parse");
    }
    return *config;
}

static RecordProbe recordProbe(const nlohmann::json& probe)
{
    return parsedPlatform(probe).recordProbes.at(0);
}

TEST(RecordProbe, UnparsedProbeDoesNotPass)
{
    EXPECT_FALSE(recordPasses(RecordProbe{}, Context{}));
}

TEST(RecordProbe, FoundPassesOnlyOnceTheBoardIsFound)
{
    const RecordProbe gpu = recordProbe("FOUND('GPU Board 0')");

    EXPECT_FALSE(recordPasses(gpu, found({"Switch Board"})));
    EXPECT_TRUE(recordPasses(gpu, found({"GPU Board 0"})));
}

TEST(RecordProbe, ProbeArrayIsJoined)
{
    const RecordProbe gpu =
        recordProbe({"FOUND('Switch Board')", "AND", "FOUND('GPU Board 0')"});

    EXPECT_FALSE(recordPasses(gpu, found({"Switch Board"})));
    EXPECT_TRUE(recordPasses(gpu, found({"Switch Board", "GPU Board 0"})));
}

TEST(RecordProbe, FoundMatchesATemplatedName)
{
    const RecordProbe gpu = recordProbe("FOUND('GPU Board $index')");

    EXPECT_TRUE(recordPasses(gpu, found({"GPU Board $index", "GPU Board 1"})));
}

TEST(RecordProbe, DBusProbeMatchesTheScannedObjects)
{
    const RecordProbe cpu = recordProbe(
        "xyz.openbmc_project.Inventory.Source.DevicePresence({'Name': 'CPU0'})");
    const MapperGetSubTreeResponse present = {
        {"/xyz/openbmc_project/GPIODeviceDetected/CPU0",
         {{"xyz.openbmc_project.Inventory.Source.DevicePresence",
           {{"Name", std::string("CPU0")}}}}}};

    EXPECT_FALSE(recordPasses(cpu, Context{}));
    EXPECT_TRUE(recordPasses(
        cpu, Context{.dbusProbeObjects = present, .foundNames = {}}));
}

TEST(RecordProbe, PlatformRejectsRecordProbeThatDoesNotParse)
{
    EXPECT_FALSE(EMConfig::fromJson(platform("AND")).has_value());
}

TEST(RecordProbe, PlatformRejectsRecordWithoutProbe)
{
    nlohmann::json config = platform("TRUE");
    config["Exposes"][0].erase("Probe");

    EXPECT_FALSE(EMConfig::fromJson(config).has_value());
}

TEST(RecordProbe, PlatformRejectsRecordsSharingAName)
{
    nlohmann::json config = platform("TRUE");
    nlohmann::json other = config["Exposes"][0];
    other["Name"] = "GPU-SMA-0";
    config["Exposes"].push_back(other);

    EXPECT_FALSE(EMConfig::fromJson(config).has_value());
}

TEST(RecordProbe, ProbeIsTakenOutOfTheRecord)
{
    const EMConfig config = parsedPlatform(
        "xyz.openbmc_project.Inventory.Source.DevicePresence({'Name': 'CPU0'})");

    ASSERT_EQ(config.recordProbes.size(), 1U);
    EXPECT_FALSE(config.exposesRecords.at(0).contains("Probe"));
    const std::vector<probe::Token>& tokens =
        config.recordProbes[0].probeTokens;
    ASSERT_EQ(tokens.size(), 1U);
    const auto& dbus = tokens[0].dbus;
    if (!dbus.has_value())
    {
        GTEST_FAIL() << "record Probe is not a D-Bus probe";
    }
    EXPECT_EQ(dbus->interface,
              "xyz.openbmc_project.Inventory.Source.DevicePresence");
}

TEST(RecordProbe, ProbeRoundTrips)
{
    for (const nlohmann::json& probe :
         {nlohmann::json("FOUND('GPU Board 0')"),
          nlohmann::json::array({"FOUND('GPU Board 0')"})})
    {
        EXPECT_EQ(parsedPlatform(probe).toJson(), platform(probe));
    }
}

TEST(RecordProbe, BoardRecordsHaveNoProbe)
{
    nlohmann::json board = platform("TRUE");
    board["Type"] = "Board";
    const std::optional<EMConfig> config = EMConfig::fromJson(board);
    if (!config.has_value())
    {
        GTEST_FAIL() << "board did not parse";
    }

    EXPECT_TRUE(config->recordProbes.empty());
    EXPECT_EQ(config->toJson(), board);
}

TEST(RecordProbe, TemplatesLeaveTheProbeAlone)
{
    const nlohmann::json probe = nlohmann::json::array(
        {"xyz.openbmc_project.FruDevice({'PRODUCT_PRODUCT_NAME': '^GPU$'})",
         "AND", "FOUND('GPU Board $index')", "AND", "FOUND('Board $bus')"});
    EMConfig config = parsedPlatform(probe);
    const DBusObject dbusObject = {
        {"xyz.openbmc_project.FruDevice", {{"BUS", uint64_t{48}}}}};
    std::optional<std::string> replaceStr;
    SystemConfiguration systemConfiguration;

    scan::detail::applyTemplatesAndExposeActions(
        config.name, config, dbusObject, 2, replaceStr, systemConfiguration);

    EXPECT_EQ(config.toJson().at("Exposes").at(0).at("Probe"), probe);
}
