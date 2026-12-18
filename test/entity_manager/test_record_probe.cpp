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

static ConfigProbe recordProbe(const nlohmann::json& probe)
{
    std::optional<ConfigProbe> parsed =
        parsedPlatform(probe).exposesRecords.at(0).probe;
    if (!parsed)
    {
        ADD_FAILURE() << "record has no Probe";
        return {};
    }
    return *parsed;
}

TEST(RecordProbe, UnparsedProbeDoesNotPass)
{
    EXPECT_FALSE(recordPasses(ConfigProbe{}, Context{}));
}

TEST(RecordProbe, FoundPassesOnlyOnceTheBoardIsFound)
{
    const ConfigProbe gpu = recordProbe("FOUND('GPU Board 0')");

    EXPECT_FALSE(recordPasses(gpu, found({"Switch Board"})));
    EXPECT_TRUE(recordPasses(gpu, found({"GPU Board 0"})));
}

TEST(RecordProbe, ProbeArrayIsJoined)
{
    const ConfigProbe gpu =
        recordProbe({"FOUND('Switch Board')", "AND", "FOUND('GPU Board 0')"});

    EXPECT_FALSE(recordPasses(gpu, found({"Switch Board"})));
    EXPECT_TRUE(recordPasses(gpu, found({"Switch Board", "GPU Board 0"})));
}

TEST(RecordProbe, FoundMatchesATemplatedName)
{
    const ConfigProbe gpu = recordProbe("FOUND('GPU Board $index')");

    EXPECT_TRUE(recordPasses(gpu, found({"GPU Board $index", "GPU Board 1"})));
}

TEST(RecordProbe, DBusProbeMatchesTheScannedObjects)
{
    const ConfigProbe cpu = recordProbe(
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

TEST(RecordProbe, RecordWithoutProbeAlwaysPasses)
{
    nlohmann::json json = platform("TRUE");
    json["Exposes"][0].erase("Probe");
    const std::optional<EMConfig> config = EMConfig::fromJson(json);
    if (!config.has_value())
    {
        GTEST_FAIL() << "platform did not parse";
    }
    const std::optional<ConfigProbe>& recordProbe =
        config->exposesRecords.at(0).probe;
    if (!recordProbe.has_value())
    {
        GTEST_FAIL() << "record has no Probe";
    }

    EXPECT_TRUE(recordPasses(*recordProbe, Context{}));
    EXPECT_EQ(config->toJson(), json);
}

TEST(RecordProbe, DeletedRecordSerializesAsNull)
{
    EXPECT_TRUE(ExposesRecord{}.toJson().is_null());
}

TEST(RecordProbe, ProbeIsTakenOutOfTheRecord)
{
    const EMConfig config = parsedPlatform(
        "xyz.openbmc_project.Inventory.Source.DevicePresence({'Name': 'CPU0'})");

    const ExposesRecord& record = config.exposesRecords.at(0);
    if (!record.probe)
    {
        GTEST_FAIL() << "record has no Probe";
    }
    EXPECT_FALSE(record.json.contains("Probe"));
    const std::vector<probe::Token>& tokens = record.probe->probeTokens;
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
        const EMConfig config = parsedPlatform(probe);
        EXPECT_EQ(config.exposesRecords.at(0).toJson(),
                  platform(probe)["Exposes"][0]);
        EXPECT_EQ(config.toJson(), platform(probe));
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

    EXPECT_FALSE(config->exposesRecords.at(0).probe.has_value());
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

TEST(RecordProbe, ChecksPathsAfterTemplateExpansion)
{
    auto json = platform("TRUE");
    auto other = json["Exposes"][0];
    other["Name"] = "GPU-SMA-$index";
    json["Exposes"].push_back(other);
    auto config = EMConfig::fromJson(json);
    if (!config.has_value())
    {
        GTEST_FAIL() << "platform did not parse";
    }
    EXPECT_TRUE(record_probe::validRecordNames(*config));

    const DBusObject dbusObject = {{"xyz.openbmc_project.FruDevice", {}}};
    std::optional<std::string> replaceStr;
    SystemConfiguration systemConfiguration;
    scan::detail::applyTemplatesAndExposeActions(
        config->name, *config, dbusObject, 0, replaceStr, systemConfiguration);
    EXPECT_FALSE(record_probe::validRecordNames(*config));
}

TEST(RecordProbe, DistinctExpandedNamesMayShareAnUnexpandedPath)
{
    auto json = platform("TRUE");
    json["Exposes"][0]["Name"] = "GPU_$index";
    auto other = json["Exposes"][0];
    other["Name"] = "GPU__index";
    json["Exposes"].push_back(other);
    auto config = EMConfig::fromJson(json);
    if (!config.has_value())
    {
        GTEST_FAIL() << "platform did not parse";
    }

    const DBusObject dbusObject = {{"xyz.openbmc_project.FruDevice", {}}};
    std::optional<std::string> replaceStr;
    SystemConfiguration systemConfiguration;
    scan::detail::applyTemplatesAndExposeActions(
        config->name, *config, dbusObject, 2, replaceStr, systemConfiguration);
    EXPECT_TRUE(record_probe::validRecordNames(*config));
}
