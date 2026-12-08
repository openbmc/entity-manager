#include "entity_manager/configuration.hpp"
#include "entity_manager/entity_manager.hpp"
#include "entity_manager/overrides.hpp"
#include "entity_manager/system_configuration.hpp"

#include <unistd.h>

#include <boost/asio/io_context.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>
#include <sdbusplus/bus.hpp>
#include <sdbusplus/server/object.hpp>
#include <xyz/openbmc_project/Logging/Create/server.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

static EMConfig makeConfig(
    const std::string& name, const std::string& type,
    const nlohmann::json& exposes,
    const nlohmann::json& extra = nlohmann::json::object())
{
    nlohmann::json json = {{"Name", name},
                           {"Type", type},
                           {"Probe", "TRUE"},
                           {"Exposes", exposes}};
    json.update(extra);
    std::optional<EMConfig> config = EMConfig::fromJson(json);
    if (!config.has_value())
    {
        throw std::invalid_argument("did not parse");
    }
    return config.value();
}

// The merge runs after template substitution, so these hold substituted
// values, such as Address 31 rather than "0x1f".
static EMConfig nicBoard()
{
    return makeConfig("OCP CX7 NIC 24", "Board",
                      nlohmann::json::array({{{"Name", "NIC Temp 24"},
                                              {"Name1", "NIC Temp 24"},
                                              {"Type", "TMP421"},
                                              {"Bus", 24},
                                              {"Address", 31}}}));
}

static EMConfig nicBoardAtOtherPosition()
{
    return makeConfig("OCP CX7 NIC 25", "Board",
                      nlohmann::json::array({{{"Name", "NIC Temp 25"},
                                              {"Type", "TMP421"},
                                              {"Bus", 25},
                                              {"Address", 31}}}));
}

static EMConfig driveBoard(const std::string& name, uint64_t bus)
{
    return makeConfig(
        name, "Board",
        {{{"Name", name + " FRU"},
          {"Type", "EEPROM"},
          {"Bus", bus},
          {"Address", 83}},
         {{"Name", name + " Temp"},
          {"Type", "NVME1000"},
          {"Bus", bus},
          {"Address", 106}}});
}

static EMConfig platformConfig(const std::string& name,
                               const nlohmann::json& overrides)
{
    return makeConfig(name, "Platform", nlohmann::json::array(),
                      {{"Overrides", overrides}});
}

static EMConfig yv4Platform(const nlohmann::json& overrides)
{
    return platformConfig("Yosemite 4 Platform", overrides);
}

static EMConfig t22Platform(const nlohmann::json& overrides)
{
    return platformConfig("Yosemite5 Bigbend Platform", overrides);
}

static const nlohmann::json nicOverride = {
    {"Address", 31},
    {"Bus", 24},
    {"Name", "NIC0"},
    {"TargetType", "TMP421"},
    {"Properties", {{"Name", "NIC0_REMOTE_TEMP_C"}, {"Name1", "NIC0_TEMP_C"}}}};

#ifndef SCHEMA_DIR
#define SCHEMA_DIR "."
#endif

static const nlohmann::json& nicRecord(const SystemConfiguration& config)
{
    return config.at("nic").exposesRecords.at(0).at("Name1");
}

static std::vector<std::string> run(
    SystemConfiguration& config, const SystemConfiguration& old = {},
    const SystemConfiguration& last = {},
    const std::unordered_set<std::string>& baseline = {})
{
    // Loaded once, since it reads every schema.
    static const schema_dbus_types::SchemaDBusTypes schemas{
        std::filesystem::path{SCHEMA_DIR}};
    return overrides::apply(config, old, last, baseline, schemas);
}

static nlohmann::json::object_t& nicObject(SystemConfiguration& config)
{
    return config.at("nic").exposesRecords.at(0);
}

static nlohmann::json driveOverride(const nlohmann::json& properties)
{
    return {{"Bus", 13},
            {"Address", 106},
            {"Name", "MB_E1S0"},
            {"TargetType", "NVME1000"},
            {"Properties", properties}};
}

TEST(Overrides, AppliesByBusAndAddress)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"other", nicBoardAtOtherPosition()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};

    std::vector<std::string> changed = run(config);

    EXPECT_TRUE(changed.empty());
    EXPECT_EQ(config.at("other").exposesRecords.at(0).at("Name"),
              "NIC Temp 25");
    EXPECT_EQ(config.at("nic").exposesRecords.at(0).at("Name"),
              "NIC0_REMOTE_TEMP_C");
    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");
}

TEST(Overrides, AppliesToTheDeviceOfTheTargetType)
{
    SystemConfiguration config{
        {"drive", driveBoard("PM9D3a 1", 13)},
        {"other", driveBoard("PM9D3a 2", 20)},
        {"platform", t22Platform(nlohmann::json::array(
                         {driveOverride({{"Name", "MB_E1S0_TEMP_C"}})}))}};

    run(config);

    EXPECT_EQ(config.at("drive").exposesRecords.at(0).at("Name"),
              "PM9D3a 1 FRU");
    EXPECT_EQ(config.at("drive").exposesRecords.at(1).at("Name"),
              "MB_E1S0_TEMP_C");
    EXPECT_EQ(config.at("other").exposesRecords.at(1).at("Name"),
              "PM9D3a 2 Temp");
}

TEST(Overrides, LeavesRecordOfAnotherType)
{
    nlohmann::json record = driveOverride({{"Name", "MB_E1S0_TEMP_C"}});
    record["Address"] = 83;
    SystemConfiguration config{
        {"drive", driveBoard("PM9D3a 1", 13)},
        {"platform", t22Platform(nlohmann::json::array({record}))}};

    run(config);

    EXPECT_EQ(config.at("drive").exposesRecords.at(0).at("Name"),
              "PM9D3a 1 FRU");
    EXPECT_EQ(config.at("drive").exposesRecords.at(1).at("Name"),
              "PM9D3a 1 Temp");
}

// A file writes Address and Bus as text such as "0x1f" while an expanded
// record holds numbers, so the selector has to compare them as numbers.
TEST(Overrides, SelectorWrittenAsTextMatchesTheExpandedRecord)
{
    nlohmann::json written = nicOverride;
    written["Address"] = "0x1f";
    written["Bus"] = "24";
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({written}))}};

    run(config);

    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");
}

// A target found in the same scan as the platform is published once, with
// the values, so nothing is published again.
TEST(Overrides, TargetAfterPlatformIsNotRepublished)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    const SystemConfiguration old{{"platform", config.at("platform")}};

    std::vector<std::string> changed = run(config, old);

    EXPECT_TRUE(changed.empty());
    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");
}

// A target that was published before its platform was found is reported as
// changed, so it is published again with the values.
TEST(Overrides, PublishedTargetGetsValuesOfNewPlatform)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    const SystemConfiguration old{{"nic", nicBoard()}};

    std::vector<std::string> changed = run(config, old);

    EXPECT_EQ(changed, std::vector<std::string>{"nic"});
    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");
}

// After a restart a target can be found before its cached platform is, so
// the cached Overrides have to apply to it.
TEST(Overrides, NewTargetGetsValuesOfCachedPlatform)
{
    SystemConfiguration config{{"nic", nicBoard()}};
    const SystemConfiguration last{
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};

    run(config, {}, last, {"platform"});

    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");
}

// A value edited at runtime, such as a persisted threshold, stays while the
// platform states the same value as before. The edit is the operator's and
// the platform has said nothing new.
TEST(Overrides, ValuesAppliedBeforeAreLeftAloneAndSoIsARuntimeEdit)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    run(config);
    nicObject(config)["Name1"] = "edited at runtime";
    const SystemConfiguration old = config;

    std::vector<std::string> changed = run(config, old);

    EXPECT_TRUE(changed.empty());
    EXPECT_EQ(nicRecord(config), "edited at runtime");
}

// A new value from the platform replaces the edit, since the platform stated
// the value again.
TEST(Overrides, ChangedPlatformValueReplacesARuntimeEdit)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    run(config);
    nicObject(config)["Name1"] = "edited at runtime";
    const SystemConfiguration old = config;
    nlohmann::json newer = nicOverride;
    newer["Properties"]["Name1"] = "NIC0_NEW_TEMP_C";
    config.insert_or_assign("platform",
                            yv4Platform(nlohmann::json::array({newer})));

    std::vector<std::string> changed = run(config, old);

    EXPECT_EQ(changed, std::vector<std::string>{"nic"});
    EXPECT_EQ(nicRecord(config), "NIC0_NEW_TEMP_C");
    EXPECT_EQ(nicObject(config).at("Name"), "NIC0_REMOTE_TEMP_C");
}

// The record goes back to what its own configuration says once nothing
// states a value for it, and nothing stays saved.
TEST(Overrides, PlatformGoneRestoresTheOriginalValues)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    run(config);
    const SystemConfiguration old = config;
    config.erase("platform");

    std::vector<std::string> changed = run(config, old);

    EXPECT_EQ(changed, std::vector<std::string>{"nic"});
    EXPECT_EQ(nicObject(config).at("Name"), "NIC Temp 24");
    EXPECT_EQ(nicRecord(config), "NIC Temp 24");
    EXPECT_TRUE(config.at("nic").overriddenValues.empty());
}

// A platform that is cached and not found yet still counts as present, so a
// scan that runs before it is found does not take the values back.
TEST(Overrides, CachedPlatformNotFoundYetKeepsTheValues)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    run(config);
    const SystemConfiguration last{{"platform", config.at("platform")}};
    const SystemConfiguration old = config;
    config.erase("platform");

    std::vector<std::string> changed = run(config, old, last, {"platform"});

    EXPECT_TRUE(changed.empty());
    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");
}

// A cached platform that is reported removed was not found again, so its
// values are taken back.
TEST(Overrides, CachedPlatformReportedRemovedRestoresTheOriginalValues)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    run(config);
    const SystemConfiguration last{{"platform", config.at("platform")}};
    const SystemConfiguration old = config;
    config.erase("platform");

    std::vector<std::string> changed = run(config, old, last, {});

    EXPECT_EQ(changed, std::vector<std::string>{"nic"});
    EXPECT_EQ(nicRecord(config), "NIC Temp 24");
}

// The cache keeps the values a platform gave. A platform that did not come
// back after a reboot has nothing to take them from, so the first scan
// restores the original ones.
TEST(Overrides, PlatformGoneWhileTheBmcWasOffRestoresOnTheFirstScan)
{
    SystemConfiguration written{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    run(written);
    std::optional<EMConfig> cached =
        EMConfig::fromJson(written.at("nic").toJson(), true);
    if (!cached.has_value())
    {
        FAIL() << "the cached configuration did not parse";
    }
    SystemConfiguration config{{"nic", cached.value()}};

    run(config);

    EXPECT_EQ(nicRecord(config), "NIC Temp 24");
}

// A property the record did not have is removed again, not left with the
// platform's value.
TEST(Overrides, ValueThePlatformAddedIsRemovedWhenThePlatformGoes)
{
    SystemConfiguration config{
        {"drive", driveBoard("PM9D3a 1", 13)},
        {"platform",
         t22Platform(nlohmann::json::array({driveOverride(
             {{"Thresholds",
               nlohmann::json::array({{{"Index", 1}, {"Value", 80}}})}})}))}};
    run(config);
    ASSERT_TRUE(config.at("drive").exposesRecords.at(1).contains("Thresholds"));
    const SystemConfiguration old = config;
    config.erase("platform");

    run(config, old);

    EXPECT_FALSE(
        config.at("drive").exposesRecords.at(1).contains("Thresholds"));
}

TEST(Overrides, RecordsWithDifferentPropertiesMerge)
{
    nlohmann::json second = nicOverride;
    second["Name"] = "NIC0 second";
    second["Properties"] = {{"PowerState", "On"}};
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform",
         yv4Platform(nlohmann::json::array({nicOverride, second}))}};

    run(config);

    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");
    EXPECT_EQ(nicObject(config).at("PowerState"), "On");
}

// Two overrides that state different values for one property leave no right
// answer, and a configuration that does that is wrong rather than unusual, so
// neither is applied and an error is logged. The properties only one of them
// states still apply.
TEST(Overrides, OnlyAPropertyTwoRecordsSetIsNotApplied)
{
    nlohmann::json second = nicOverride;
    second["Name"] = "NIC0 second";
    second["Properties"] = {{"Name1", "NIC1_TEMP_C"}};
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform",
         yv4Platform(nlohmann::json::array({nicOverride, second}))}};

    run(config);

    EXPECT_EQ(nicRecord(config), "NIC Temp 24");
    EXPECT_EQ(nicObject(config).at("Name"), "NIC0_REMOTE_TEMP_C");
}

// An override cannot say which of two identical records it means, and
// applying it to both would give the second the values meant for one.
TEST(Overrides, RecordSelectingTwoRecordsAppliesToNone)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"copy", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};

    run(config);

    EXPECT_EQ(nicRecord(config), "NIC Temp 24");
    EXPECT_EQ(config.at("copy").exposesRecords.at(0).at("Name1"),
              "NIC Temp 24");
}

// Two instances of a platform configuration mean the Probes overlap, since it
// describes one system, and nothing says which instance is right.
TEST(Overrides, SeveralInstancesOfOnePlatformApplyNone)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform 1", yv4Platform(nlohmann::json::array({nicOverride}))},
        {"platform 2", yv4Platform(nlohmann::json::array({nicOverride}))}};

    run(config);

    EXPECT_EQ(nicRecord(config), "NIC Temp 24");
}

// Values saved for a record that no longer exists cannot be taken back, so
// they are dropped instead of being kept for ever.
TEST(Overrides, ValuesSavedForARecordThatIsGoneAreDropped)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    run(config);
    nicObject(config).clear();
    config.erase("platform");

    run(config);

    EXPECT_TRUE(config.at("nic").overriddenValues.empty());
}

// The cache keeps what was saved so that a restart can take it back, while a
// file written by hand has no such key.
TEST(Overrides, SavedValuesSurviveTheCacheButAreNotValidInAFile)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    run(config);
    const nlohmann::json json = config.at("nic").toJson();

    std::optional<EMConfig> cached = EMConfig::fromJson(json, true);

    if (!cached.has_value())
    {
        FAIL() << "the cached configuration did not parse";
    }
    EXPECT_EQ(cached.value().toJson(), json);
    EXPECT_FALSE(EMConfig::fromJson(json).has_value());
    EXPECT_FALSE(json.at("Exposes").at(0).contains("OverriddenValues"));
}

TEST(Overrides, ConfigurationsWithoutThemAreLeftAsTheyAre)
{
    SystemConfiguration config{{"nic", nicBoard()},
                               {"drive", driveBoard("PM9D3a 1", 13)}};
    const nlohmann::json before = {{"nic", config.at("nic").toJson()},
                                   {"drive", config.at("drive").toJson()}};

    std::vector<std::string> changed = run(config, config);

    EXPECT_TRUE(changed.empty());
    EXPECT_EQ(before, (nlohmann::json{{"nic", config.at("nic").toJson()},
                                      {"drive", config.at("drive").toJson()}}));
}

static nlohmann::json thresholdOverride(const nlohmann::json& indexes)
{
    nlohmann::json thresholds = nlohmann::json::array();
    for (const nlohmann::json& index : indexes)
    {
        thresholds.push_back({{"Direction", "greater than"},
                              {"Index", index},
                              {"Name", "upper critical"},
                              {"Severity", 1},
                              {"Value", 80}});
    }
    nlohmann::json record = nicOverride;
    record["Properties"] = {{"Thresholds", thresholds}};
    return record;
}

static bool thresholdsApplied(const nlohmann::json& indexes,
                              const nlohmann::json& extraKeys)
{
    EMConfig board = nicBoard();
    for (const auto& [key, value] : extraKeys.items())
    {
        board.exposesRecords.at(0)[key] = value;
    }
    SystemConfiguration config{
        {"nic", board},
        {"platform",
         yv4Platform(nlohmann::json::array({thresholdOverride(indexes)}))}};
    run(config);
    return nicObject(config).contains("Thresholds");
}

// Thresholds replace the record's array and each entry's Index names one of
// its sensors (see thresholdsFit), so the tests below vary which indexes the
// record has.
TEST(Overrides, ThresholdsForTheSensorsOfTheRecordApply)
{
    EXPECT_TRUE(thresholdsApplied({1, 2}, nlohmann::json::object()));
}

TEST(Overrides, ThresholdsForASensorTheRecordLacksAreNotApplied)
{
    EXPECT_FALSE(thresholdsApplied({1, 3}, nlohmann::json::object()));
}

// Index k is Name{k-1}, so a name missing before it leaves the entry without
// a sensor.
TEST(Overrides, ThresholdsAfterAGapInTheNamesAreNotApplied)
{
    EXPECT_FALSE(thresholdsApplied({4}, {{"Name3", "NIC Temp 24 d"}}));
}

TEST(Overrides, ThresholdsWithoutAnIndexAreNotApplied)
{
    nlohmann::json record = thresholdOverride({1});
    record["Properties"]["Thresholds"][0].erase("Index");
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"platform", yv4Platform(nlohmann::json::array({record}))}};

    run(config);

    EXPECT_FALSE(nicObject(config).contains("Thresholds"));
}

// An NVME1000 record has one sensor, which is Index 1.
TEST(Overrides, ThresholdsForAnNvmeSensorApply)
{
    SystemConfiguration config{
        {"drive", driveBoard("PM9D3a 1", 13)},
        {"platform", t22Platform(nlohmann::json::array({driveOverride(
                         {{"Thresholds",
                           {{{"Direction", "greater than"},
                             {"Index", 1},
                             {"Name", "upper critical"},
                             {"Severity", 1},
                             {"Value", 80}}}}})}))}};

    run(config);

    EXPECT_TRUE(config.at("drive").exposesRecords.at(1).contains("Thresholds"));
}

// A temp channel that Labels leaves out has no sensor, so thresholds for it
// would replace working ones.
TEST(Overrides, ThresholdsOnlyForChannelsThatLabelsListApply)
{
    const nlohmann::json labels = {{"Labels", {"temp2"}}};

    EXPECT_FALSE(thresholdsApplied({1}, labels));
    EXPECT_TRUE(thresholdsApplied({2}, labels));
}

TEST(Overrides, ThresholdsForAnIioSensorApply)
{
    EXPECT_TRUE(thresholdsApplied({2}, {{"NamePressure", "Pressure"}}));
}

class OverridesFiles : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        dir = std::filesystem::temp_directory_path() /
              ("em_overrides_" + std::to_string(getpid()));
        std::filesystem::create_directories(dir);
    }

    void TearDown() override
    {
        std::filesystem::remove_all(dir);
    }

    // The schema accepts an Address written as text such as "0x1f", so the
    // loaded record has to hold the number the selector compares.
    size_t loaded(nlohmann::json overrides)
    {
        for (nlohmann::json& record : overrides)
        {
            record["Address"] = "0x1f";
        }
        std::ofstream(dir / "platform.json") << nlohmann::json{
            {"Name", "Platform"},
            {"Type", "Platform"},
            {"Probe", "TRUE"},
            {"Exposes", nlohmann::json::array()},
            {"Overrides", overrides}}.dump();
        return Configuration({dir}, SCHEMA_DIR).configurations.size();
    }

    std::filesystem::path dir;
};

TEST_F(OverridesFiles, ARecordTheSchemaAllowsLoads)
{
    EXPECT_EQ(loaded(nlohmann::json::array({thresholdOverride({1, 2})})), 1U);
}

TEST_F(OverridesFiles, ThresholdsWithoutAnIndexDropTheConfiguration)
{
    nlohmann::json record = thresholdOverride({1});
    record["Properties"]["Thresholds"][0].erase("Index");

    EXPECT_EQ(loaded(nlohmann::json::array({record})), 0U);
}

TEST_F(OverridesFiles, NvmeThresholdsWithoutAnIndexDropTheConfiguration)
{
    nlohmann::json record = driveOverride(
        {{"Thresholds",
          {{{"Direction", "greater than"},
            {"Name", "upper critical"},
            {"Severity", 1},
            {"Value", 80}}}}});

    EXPECT_EQ(loaded(nlohmann::json::array({record})), 0U);
}

TEST_F(OverridesFiles, APropertyTheSchemaDoesNotListDropsTheConfiguration)
{
    nlohmann::json record = nicOverride;
    record["Properties"]["Address"] = 32;

    EXPECT_EQ(loaded(nlohmann::json::array({record})), 0U);
}

TEST_F(OverridesFiles, AMisspelledKeyDropsTheConfiguration)
{
    nlohmann::json record = nicOverride;
    record["Propertys"] = record["Properties"];
    record.erase("Properties");

    EXPECT_EQ(loaded(nlohmann::json::array({record})), 0U);
}

TEST_F(OverridesFiles, ATargetTypeTheSchemaDoesNotListDropsTheConfiguration)
{
    nlohmann::json record = nicOverride;
    record["TargetType"] = "NotASensor";

    EXPECT_EQ(loaded(nlohmann::json::array({record})), 0U);
}

static EMConfig referrer(const std::string& name, const nlohmann::json& inputs)
{
    return makeConfig(name, "Board",
                      {{{"Name", name + " Zone"},
                        {"Type", "Pid"},
                        {"Inputs", inputs},
                        {"Outputs", nlohmann::json::array()}}});
}

static nlohmann::json renameOnly()
{
    nlohmann::json record = nicOverride;
    record["Properties"] = {{"Name1", "NIC0_TEMP_C"}};
    return record;
}

static std::string nicName(SystemConfiguration& config)
{
    return nicObject(config).at("Name1").get<std::string>();
}

static SystemConfiguration renameWith(const std::string& key,
                                      const EMConfig& other)
{
    EMConfig board = nicBoard();
    SystemConfiguration config{
        {"nic", board},
        {"platform", yv4Platform(nlohmann::json::array({renameOnly()}))}};
    config.insert_or_assign(key, other);
    return config;
}

// A sensor is referred to by its name, so a rename that leaves a reference
// with nothing to refer to is not applied (see renameBlocked).
TEST(Overrides, RenameIsNotAppliedWhileTheBoardRefersToTheOldName)
{
    EMConfig board = nicBoard();
    board.exposesRecords.push_back(
        {{"Name", "Zone"},
         {"Type", "Pid"},
         {"Inputs", {"NIC Temp 24"}},
         {"Outputs", nlohmann::json::array()}});
    SystemConfiguration config{
        {"nic", board},
        {"platform", yv4Platform(nlohmann::json::array({renameOnly()}))}};

    run(config);

    EXPECT_EQ(nicName(config), "NIC Temp 24");
}

TEST(Overrides, RenameIsNotAppliedWhileTheBoardRefersToALabelOfTheOldName)
{
    EMConfig board = nicBoard();
    board.exposesRecords.push_back(
        {{"Name", "Zone"},
         {"Type", "Pid"},
         {"Inputs", {"NIC Temp 24 temp1"}},
         {"Outputs", nlohmann::json::array()}});
    SystemConfiguration config{
        {"nic", board},
        {"platform", yv4Platform(nlohmann::json::array({renameOnly()}))}};

    run(config);

    EXPECT_EQ(nicName(config), "NIC Temp 24");
}

// A reference in another configuration is logged, but only the board's own
// references stop the rename, so it still applies.
TEST(Overrides, RenameIsAppliedWhenAnotherConfigurationRefersToTheOldName)
{
    SystemConfiguration config =
        renameWith("zone", referrer("Zone", {"NIC Temp 24"}));

    run(config);

    EXPECT_EQ(nicName(config), "NIC0_TEMP_C");
    EXPECT_EQ(config.at("zone").exposesRecords.at(0).at("Inputs"),
              nlohmann::json::array({"NIC Temp 24"}));
}

// Only the properties the schemas mark as sensor references are read, so a
// list that merely holds the name does not stop the rename.
TEST(Overrides, RenameIsAppliedWhenThePropertyIsNotAReference)
{
    EMConfig board = nicBoard();
    board.exposesRecords.push_back(
        {{"Name", "Zone"}, {"Type", "Pid"}, {"Zones", {"NIC Temp 24"}}});
    SystemConfiguration config{
        {"nic", board},
        {"platform", yv4Platform(nlohmann::json::array({renameOnly()}))}};

    run(config);

    EXPECT_EQ(nicName(config), "NIC0_TEMP_C");
}

// A name another sensor already has is not taken, since both would be
// published under it.
TEST(Overrides, RenameToANameAnotherSensorHasIsNotApplied)
{
    SystemConfiguration config =
        renameWith("other", makeConfig("Other", "Board",
                                       {{{"Name", "NIC0_TEMP_C"},
                                         {"Type", "TMP421"},
                                         {"Bus", 3},
                                         {"Address", 77}}}));

    run(config);

    EXPECT_EQ(nicName(config), "NIC Temp 24");
}

// A reference that is not a plain name is read as a regular expression, so
// renaming to a name it matches would put the sensor where it was not.
TEST(Overrides, RenameIsNotAppliedWhenARegexReferenceWouldMatchTheNewName)
{
    SystemConfiguration config =
        renameWith("zone", referrer("Zone", {"NIC0_.*_C"}));

    run(config);

    EXPECT_EQ(nicName(config), "NIC Temp 24");
}

// A rename is checked every scan, so the result is that of a boot with the
// same configurations.
TEST(Overrides, RenameFollowsASensorThatLaterAppearsAndGoes)
{
    SystemConfiguration config = renameWith("zone", referrer("Zone", {}));
    run(config);
    ASSERT_EQ(nicName(config), "NIC0_TEMP_C");

    SystemConfiguration old = config;
    config.insert_or_assign("other", makeConfig("Other", "Board",
                                                {{{"Name", "NIC0_TEMP_C"},
                                                  {"Type", "TMP421"},
                                                  {"Bus", 3},
                                                  {"Address", 77}}}));
    run(config, old);
    EXPECT_EQ(nicName(config), "NIC Temp 24");

    old = config;
    config.erase("other");
    run(config, old);
    EXPECT_EQ(nicName(config), "NIC0_TEMP_C");
}

TEST(Overrides, SelectorIsStoredAsNumbers)
{
    nlohmann::json written = nicOverride;
    written["Address"] = "0x1f";
    written["Bus"] = "24";

    EMConfig config = yv4Platform(nlohmann::json::array({written}));

    ASSERT_EQ(config.overrides.size(), 1U);
    EXPECT_EQ(config.overrides.at(0).bus, 24U);
    EXPECT_EQ(config.overrides.at(0).address, 31U);
}

TEST(Overrides, SurviveTheRoundTripThroughJson)
{
    EMConfig config = yv4Platform(nlohmann::json::array({nicOverride}));

    nlohmann::json json = config.toJson();
    std::optional<EMConfig> again = EMConfig::fromJson(json);

    EXPECT_EQ(json.at("Overrides"), nlohmann::json::array({nicOverride}));
    if (!again.has_value())
    {
        FAIL() << "the serialized configuration did not parse";
    }
    EXPECT_EQ(again.value().toJson(), json);
}

TEST(Overrides, ConfigurationWithoutThemHasNoKey)
{
    EXPECT_FALSE(nicBoard().toJson().contains("Overrides"));
    EXPECT_FALSE(platformConfig("Platform", nlohmann::json::array())
                     .toJson()
                     .contains("Overrides"));
}

// A board configuration is shared by every platform that uses it, so it
// cannot decide values for another configuration's records.
TEST(Overrides, OnlyAPlatformConfigurationMayHaveThem)
{
    EXPECT_FALSE(EMConfig::fromJson({{"Name", "Board"},
                                     {"Type", "Board"},
                                     {"Probe", "TRUE"},
                                     {"Exposes", nlohmann::json::array()},
                                     {"Overrides", {nicOverride}}})
                     .has_value());
}

// A record that cannot select a record or state a value is rejected when the
// file is read, so a mistake in the file is reported where it was written.
TEST(Overrides, MalformedRecordRejectsTheConfiguration)
{
    const auto parses = [](const nlohmann::json& record) {
        return EMConfig::fromJson({{"Name", "Platform"},
                                   {"Type", "Platform"},
                                   {"Probe", "TRUE"},
                                   {"Exposes", nlohmann::json::array()},
                                   {"Overrides", {record}}})
            .has_value();
    };
    ASSERT_TRUE(parses(nicOverride));

    nlohmann::json noType = nicOverride;
    noType.erase("TargetType");
    EXPECT_FALSE(parses(noType));

    nlohmann::json noBus = nicOverride;
    noBus.erase("Bus");
    EXPECT_FALSE(parses(noBus));

    nlohmann::json textBus = nicOverride;
    textBus["Bus"] = "not a number";
    EXPECT_FALSE(parses(textBus));

    nlohmann::json properties = nicOverride;
    properties["Properties"] = nlohmann::json::array({"Name"});
    EXPECT_FALSE(parses(properties));

    nlohmann::json empty = nicOverride;
    empty["Properties"] = nlohmann::json::object();
    EXPECT_FALSE(parses(empty));

    nlohmann::json unknown = nicOverride;
    unknown["Board"] = "OCP CX7 NIC 24";
    EXPECT_FALSE(parses(unknown));

    nlohmann::json templated = nicOverride;
    templated["Properties"]["Name"] = "NIC$bus_TEMP_C";
    EXPECT_FALSE(parses(templated));
}

// lg2::commit blocks on its Create call, so the logging service has to answer
// from its own connection and thread while the scan waits for it.
using FakeLoggingInherits = sdbusplus::server::object_t<
    sdbusplus::server::xyz::openbmc_project::logging::Create>;

class FakeLogging : public FakeLoggingInherits
{
  public:
    explicit FakeLogging(sdbusplus::bus_t& bus) :
        FakeLoggingInherits(bus, "/xyz/openbmc_project/logging")
    {}

    sdbusplus::object_path create(
        std::string message,
        sdbusplus::common::xyz::openbmc_project::logging::Entry::
            Level /*level*/,
        std::map<std::string, std::string> additionalData) override;

    sdbusplus::object_path createWithFFDCFiles(
        std::string /*message*/,
        sdbusplus::common::xyz::openbmc_project::logging::Entry::
            Level /*level*/,
        std::map<std::string, std::string> /*additionalData*/,
        std::vector<std::tuple<FFDCFormat, uint8_t, uint8_t,
                               sdbusplus::message::unix_fd>> /*ffdc*/) override
    {
        return {};
    }

    std::vector<std::pair<std::string, std::string>> created();

  private:
    std::mutex mutex;
    std::vector<std::pair<std::string, std::string>> entries;
};

sdbusplus::object_path FakeLogging::create(
    std::string message,
    sdbusplus::common::xyz::openbmc_project::logging::Entry::Level /*level*/,
    std::map<std::string, std::string> additionalData)
{
    std::lock_guard lock(mutex);
    entries.emplace_back(std::move(message), additionalData["IDENTIFIER_PATH"]);
    return sdbusplus::object_path("/xyz/openbmc_project/logging/entry/1");
}

std::vector<std::pair<std::string, std::string>> FakeLogging::created()
{
    std::lock_guard lock(mutex);
    return entries;
}

// EntityManager sends its initial power-state query when it is built and the
// call is leaked unless it completes while its callback target is alive.
static void drainPendingBusCalls(sdbusplus::asio::connection& bus)
{
    uint64_t timeout = 0;
    ASSERT_GE(bus.get_timeout(&timeout), 0);
    while (timeout != std::numeric_limits<uint64_t>::max())
    {
        ASSERT_NE(bus.get_io_context().run_one(), 0);
        ASSERT_GE(bus.get_timeout(&timeout), 0);
    }
}

// Runs onScanComplete as a rescan does, so what reaches D-Bus and the event
// log is checked, not only the merged configuration.
class OverridesScan : public ::testing::Test
{
  protected:
    OverridesScan();
    ~OverridesScan() override;

    void scan(const SystemConfiguration& found, const SystemConfiguration& old);
    std::vector<std::string> published(const std::string& key);

    sdbusplus::bus_t logBus = sdbusplus::bus::new_bus();
    FakeLogging logging{logBus};
    std::atomic<bool> stop = false;
    std::thread logThread;

    boost::asio::io_context busIo;
    std::shared_ptr<sdbusplus::asio::connection> bus =
        std::make_shared<sdbusplus::asio::connection>(
            busIo, sdbusplus::bus::new_default_user());
    boost::asio::io_context io;
    EntityManager em{bus, io, {}, {}};
};

OverridesScan::OverridesScan()
{
    logBus.request_name("xyz.openbmc_project.Logging");
    logThread = std::thread([this] {
        while (!stop)
        {
            logBus.process_discard();
            logBus.wait(std::chrono::milliseconds(10));
        }
    });
}

OverridesScan::~OverridesScan()
{
    drainPendingBusCalls(*bus);
    stop = true;
    logThread.join();
}

void OverridesScan::scan(const SystemConfiguration& found,
                         const SystemConfiguration& old)
{
    em.systemConfiguration = found;
    em.onScanComplete(0, old, {});
    // poll() leaves io stopped once it runs out of work, which would keep the
    // publish of a second scan from running.
    io.restart();
    io.poll();
}

std::vector<std::string> OverridesScan::published(const std::string& key)
{
    std::vector<std::string> names;
    for (const auto& weak :
         em.dbus_interface.getDeviceInterfaces(em.systemConfiguration.at(key)))
    {
        if (auto iface = weak.lock())
        {
            names.push_back(iface->get_object_path().filename());
        }
    }
    return names;
}

TEST_F(OverridesScan, PlatformAfterTargetRepublishesTarget)
{
    scan({{"nic", nicBoard()}}, {});
    const SystemConfiguration old = em.systemConfiguration;

    scan({{"nic", nicBoard()},
          {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}},
         old);

    std::vector<std::string> names = published("nic");
    EXPECT_TRUE(std::ranges::contains(names, "NIC0_REMOTE_TEMP_C"));
    EXPECT_FALSE(std::ranges::contains(names, "NIC_Temp_24"));
    // The device did not change, so the second scan logs the platform and
    // nothing for the NIC.
    const std::string added = "xyz.openbmc_project.Inventory.InventoryAdded";
    EXPECT_EQ(
        logging.created(),
        (std::vector<std::pair<std::string, std::string>>{
            {added,
             "/xyz/openbmc_project/inventory/system/board/OCP_CX7_NIC_24"},
            {added,
             "/xyz/openbmc_project/inventory/system/platform/Yosemite_4_Platform"}}));
}

TEST_F(OverridesScan, CachedPlatformThatNeverCameBackRestoresTheTarget)
{
    em.lastConfig = {
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    em.cachedBaseline = {"platform"};
    scan({{"nic", nicBoard()}}, {});
    ASSERT_TRUE(std::ranges::contains(published("nic"), "NIC0_REMOTE_TEMP_C"));

    // The removed timer erases the key and calls this once it reports the
    // platform removed, which a test cannot wait for.
    em.cachedBaseline.clear();
    em.applyOverridesAfterRemoval();
    io.restart();
    io.poll();

    std::vector<std::string> names = published("nic");
    EXPECT_TRUE(std::ranges::contains(names, "NIC_Temp_24"));
    EXPECT_FALSE(std::ranges::contains(names, "NIC0_REMOTE_TEMP_C"));
}
