#include "entity_manager/em_config.hpp"
#include "entity_manager/probe_lexer.hpp"
#include "entity_manager/record_probe.hpp"
#include "entity_manager/system_configuration.hpp"
#include "utils.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using record_probe::Change;
using record_probe::Context;
using record_probe::makeContext;
using record_probe::recordChange;
using record_probe::recordPasses;

static EMConfig boardConfig(const std::string& name)
{
    EMConfig config;
    config.name = name;
    config.type = "Board";
    config.probeStmt = {"TRUE"};
    config.exposesRecords = {
        nlohmann::json::object_t{{"Name", "Temp"}, {"Type", "TMP75"}}};
    return config;
}

static nlohmann::json toJson(const SystemConfiguration& systemConfiguration)
{
    nlohmann::json json = nlohmann::json::object();
    for (const auto& [id, config] : systemConfiguration)
    {
        json[id] = config.toJson();
    }
    return json;
}

static Context foundBoards(const SystemConfiguration& systemConfiguration)
{
    return makeContext({}, toJson(systemConfiguration));
}

static nlohmann::json::object_t record(const std::string& probe)
{
    return nlohmann::json::object_t{
        {"Name", "GPU_SMA_0"}, {"Type", "MCTPUSBDevice"}, {"Probe", probe}};
}

TEST(RecordProbe, ContextHasTheConfigurationNames)
{
    const Context context = foundBoards({{"1234", boardConfig("Switch Board")},
                                         {"5678", boardConfig("GPU Board 0")}});

    EXPECT_EQ(context.foundNames,
              (std::vector<std::string>{"Switch Board", "GPU Board 0"}));
}

TEST(RecordProbe, RecordWithoutProbeDoesNotPass)
{
    const nlohmann::json::object_t gpu{{"Name", "GPU_SMA_0"},
                                       {"Type", "MCTPUSBDevice"}};

    EXPECT_FALSE(recordPasses(gpu, Context{}));
}

TEST(RecordProbe, FoundPassesOnlyOnceTheBoardIsFound)
{
    const auto gpu = record("FOUND('GPU Board 0')");

    EXPECT_FALSE(recordPasses(
        gpu, foundBoards({{"1234", boardConfig("Switch Board")}})));
    EXPECT_TRUE(
        recordPasses(gpu, foundBoards({{"5678", boardConfig("GPU Board 0")}})));
}

TEST(RecordProbe, ProbeArrayIsJoined)
{
    nlohmann::json::object_t gpu = record("");
    gpu["Probe"] = {"FOUND('Switch Board')", "AND", "FOUND('GPU Board 0')"};

    EXPECT_FALSE(recordPasses(
        gpu, foundBoards({{"1234", boardConfig("Switch Board")}})));
    EXPECT_TRUE(
        recordPasses(gpu, foundBoards({{"1234", boardConfig("Switch Board")},
                                       {"5678", boardConfig("GPU Board 0")}})));
}

TEST(RecordProbe, DBusProbeMatchesTheScannedObjects)
{
    const auto cpu = record(
        "xyz.openbmc_project.Inventory.Source.DevicePresence({'Name': 'CPU0'})");
    const MapperGetSubTreeResponse present = {
        {"/xyz/openbmc_project/GPIODeviceDetected/CPU0",
         {{"xyz.openbmc_project.Inventory.Source.DevicePresence",
           {{"Name", std::string("CPU0")}}}}}};

    EXPECT_FALSE(recordPasses(cpu, makeContext({}, nlohmann::json::object())));
    EXPECT_TRUE(
        recordPasses(cpu, makeContext(present, nlohmann::json::object())));
}

TEST(RecordProbe, InvalidProbeDoesNotPass)
{
    EXPECT_FALSE(recordPasses(record("FOUND('GPU Board 0') AND"), Context{}));
}

TEST(RecordProbe, RecordFollowsItsProbe)
{
    const auto gpu = record("FOUND('GPU Board 0')");
    const Context withoutGpu =
        foundBoards({{"1234", boardConfig("Switch Board")}});
    const Context withGpu = foundBoards({{"1234", boardConfig("Switch Board")},
                                         {"5678", boardConfig("GPU Board 0")}});

    EXPECT_EQ(recordChange(gpu, withoutGpu, withGpu), Change::publish);
    EXPECT_EQ(recordChange(gpu, withGpu, withoutGpu), Change::withdraw);
    EXPECT_EQ(recordChange(gpu, withGpu, withGpu), Change::none);
    EXPECT_EQ(recordChange(gpu, withoutGpu, withoutGpu), Change::none);
}

TEST(RecordProbe, PlatformRejectsRecordProbeThatDoesNotParse)
{
    const nlohmann::json platform = {
        {"Name", "Test Platform"},
        {"Type", "Platform"},
        {"Probe", "TRUE"},
        {"Exposes",
         {{{"Name", "GPU_SMA_0"},
           {"Type", "MCTPUSBDevice"},
           {"Probe", "AND"}}}}};

    EXPECT_FALSE(EMConfig::fromJson(platform).has_value());
}

TEST(RecordProbe, PlatformRejectsRecordWithoutProbe)
{
    const nlohmann::json platform = {
        {"Name", "Test Platform"},
        {"Type", "Platform"},
        {"Probe", "TRUE"},
        {"Exposes", {{{"Name", "GPU_SMA_0"}, {"Type", "MCTPUSBDevice"}}}}};

    EXPECT_FALSE(EMConfig::fromJson(platform).has_value());
}

TEST(RecordProbe, PlatformCollectsRecordProbeTokens)
{
    const nlohmann::json platform = {
        {"Name", "Test Platform"},
        {"Type", "Platform"},
        {"Probe", "TRUE"},
        {"Exposes",
         {{{"Name", "CPU0"},
           {"Type", "MCTPUSBDevice"},
           {"Probe", "xyz.openbmc_project.Inventory.Source.DevicePresence("
                     "{'Name': 'CPU0'})"}}}}};

    const std::optional<EMConfig> config = EMConfig::fromJson(platform);
    if (!config.has_value())
    {
        GTEST_FAIL() << "platform did not parse";
    }
    const std::vector<probe::Token>& tokens = config->recordProbeTokens;
    ASSERT_EQ(tokens.size(), 1U);
    const auto& dbus = tokens[0].dbus;
    if (!dbus.has_value())
    {
        GTEST_FAIL() << "record Probe is not a D-Bus probe";
    }
    EXPECT_EQ(dbus->interface,
              "xyz.openbmc_project.Inventory.Source.DevicePresence");
}
