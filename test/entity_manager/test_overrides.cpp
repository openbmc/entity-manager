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
#include <sdbusplus/bus/match.hpp>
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
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <variant>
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
    return config.at("nic").exposesRecords.at(0).json.at("Name1");
}

static std::vector<std::string> run(
    SystemConfiguration& config, const SystemConfiguration& old = {},
    const SystemConfiguration& last = {},
    const std::unordered_set<std::string>& baseline = {},
    const nlohmann::json::object_t* added = nullptr)
{
    // Loaded once, since it reads every schema.
    static const schema_dbus_types::SchemaDBusTypes schemas{
        std::filesystem::path{SCHEMA_DIR}};
    return overrides::apply(config, old, last, baseline, schemas, added);
}

static nlohmann::json::object_t& nicObject(SystemConfiguration& config)
{
    return config.at("nic").exposesRecords.at(0).json;
}

static SystemConfiguration nicWithPlatform(
    const nlohmann::json& overrides = nlohmann::json::array({nicOverride}))
{
    return {{"nic", nicBoard()}, {"platform", yv4Platform(overrides)}};
}

static nlohmann::json driveOverride(const nlohmann::json& properties)
{
    return {{"Bus", 13},
            {"Address", 106},
            {"Name", "MB_E1S0"},
            {"TargetType", "NVME1000"},
            {"Properties", properties}};
}

// The Override selects a record by Bus, Address and TargetType, so a second NIC
// at another position and a drive's FRU record keep their own values.
TEST(Overrides, AppliesByBusAddressAndTargetType)
{
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"other", nicBoardAtOtherPosition()},
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};

    std::vector<std::string> changed = run(config);

    EXPECT_TRUE(changed.empty());
    EXPECT_EQ(config.at("other").exposesRecords.at(0).json.at("Name"),
              "NIC Temp 25");
    EXPECT_EQ(config.at("nic").exposesRecords.at(0).json.at("Name"),
              "NIC0_REMOTE_TEMP_C");
    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");

    // An Override selects by TargetType, Bus and Address, so a FRU record or
    // the same record at another Bus is left alone.
    SystemConfiguration drives{
        {"drive", driveBoard("PM9D3a 1", 13)},
        {"other", driveBoard("PM9D3a 2", 20)},
        {"platform", t22Platform(nlohmann::json::array(
                         {driveOverride({{"Name", "MB_E1S0_TEMP_C"}})}))}};

    run(drives);

    EXPECT_EQ(drives.at("drive").exposesRecords.at(0).json.at("Name"),
              "PM9D3a 1 FRU");
    EXPECT_EQ(drives.at("drive").exposesRecords.at(1).json.at("Name"),
              "MB_E1S0_TEMP_C");
    EXPECT_EQ(drives.at("other").exposesRecords.at(1).json.at("Name"),
              "PM9D3a 2 Temp");
}

// A value the platform states that the record already has changes nothing, so
// the NIC, which was published before the platform, is not published again.
TEST(Overrides, ValueTheRecordAlreadyHasIsNotAChange)
{
    nlohmann::json same = nicOverride;
    same["Properties"] = {{"Name1", "NIC Temp 24"}};
    SystemConfiguration config = nicWithPlatform(nlohmann::json::array({same}));
    const SystemConfiguration old{{"nic", nicBoard()}};

    EXPECT_TRUE(run(config, old).empty());
}

// A record that is not of the TargetType is left alone, even when the Bus and
// Address of the Override select it.
TEST(Overrides, LeavesRecordOfAnotherType)
{
    nlohmann::json record = driveOverride({{"Name", "MB_E1S0_TEMP_C"}});
    record["Address"] = 83;
    SystemConfiguration config{
        {"drive", driveBoard("PM9D3a 1", 13)},
        {"platform", t22Platform(nlohmann::json::array({record}))}};

    run(config);

    EXPECT_EQ(config.at("drive").exposesRecords.at(0).json.at("Name"),
              "PM9D3a 1 FRU");
    EXPECT_EQ(config.at("drive").exposesRecords.at(1).json.at("Name"),
              "PM9D3a 1 Temp");
}

// A target found after its platform is published once, with the values, so
// nothing is published again.
TEST(Overrides, TargetAfterPlatformIsNotRepublished)
{
    SystemConfiguration config = nicWithPlatform();
    const SystemConfiguration old{{"platform", config.at("platform")}};

    std::vector<std::string> changed = run(config, old);

    EXPECT_TRUE(changed.empty());
    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");
}

// A target that was published before its platform was found is reported as
// changed, so it is published again with the values.
TEST(Overrides, PublishedTargetGetsValuesOfNewPlatform)
{
    SystemConfiguration config = nicWithPlatform();
    const SystemConfiguration old{{"nic", nicBoard()}};

    std::vector<std::string> changed = run(config, old);

    EXPECT_EQ(changed, std::vector<std::string>{"nic"});
    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");
}

// A runtime edit stays while the platform states the same value as before,
// since the platform has said nothing new, and a new value replaces the edit.
TEST(Overrides, ARuntimeEditStaysUntilThePlatformStatesANewValue)
{
    SystemConfiguration config = nicWithPlatform();
    run(config);
    nicObject(config)["Name1"] = "edited at runtime";
    SystemConfiguration old = config;

    EXPECT_TRUE(run(config, old).empty());
    EXPECT_EQ(nicRecord(config), "edited at runtime");

    nlohmann::json newer = nicOverride;
    newer["Properties"]["Name1"] = "NIC0_NEW_TEMP_C";
    config.insert_or_assign("platform",
                            yv4Platform(nlohmann::json::array({newer})));

    std::vector<std::string> changed = run(config, old);

    EXPECT_EQ(changed, std::vector<std::string>{"nic"});
    EXPECT_EQ(nicRecord(config), "NIC0_NEW_TEMP_C");
    EXPECT_EQ(nicObject(config).at("Name"), "NIC0_REMOTE_TEMP_C");

    // The edit after that is against the new value.
    nicObject(config)["Name1"] = "edited again";
    old = config;

    EXPECT_TRUE(run(config, old).empty());
    EXPECT_EQ(nicRecord(config), "edited again");
}

// A second record that is selected like the first, as AddObject can put in the
// slot before it, makes the Override select two, so its values are taken
// back. They go back to the record they were written to, which is not the one
// that was just added, whichever comes first and whatever the two hold: the
// added one may hold the same values, and the other one a value that was
// edited at runtime.
TEST(Overrides, SavedValuesGoBackToTheRecordThatWasNotJustAdded)
{
    for (bool addedFirst : {true, false})
    {
        SystemConfiguration config = nicWithPlatform();
        run(config);
        std::vector<ExposesRecord>& records = config.at("nic").exposesRecords;
        nlohmann::json::object_t twin = records.at(0).json;
        twin["Name"] = "Added";
        records.at(0).json["Name1"] = "edited";
        records.insert(addedFirst ? records.begin() : records.end(),
                       ExposesRecord(twin));
        const size_t added = addedFirst ? 0 : 1;

        run(config, {}, {}, {}, &records.at(added).json);

        EXPECT_EQ(records.at(added).json, twin);
        EXPECT_EQ(records.at(1 - added).json.at("Name"), "NIC Temp 24");
        EXPECT_EQ(records.at(1 - added).json.at("Name1"), "NIC Temp 24");
        EXPECT_TRUE(config.at("nic").overriddenValues.empty());
    }
}

// A number set at runtime is stored as a double, and the record is still the
// one the Override selects and the one the values were saved for.
TEST(Overrides, RecordWhoseAddressWasSetAtRuntimeIsStillSelected)
{
    SystemConfiguration config = nicWithPlatform();
    nicObject(config)["Address"] = 31.0;

    run(config);

    EXPECT_EQ(nicObject(config).at("Name"), "NIC0_REMOTE_TEMP_C");

    config.erase("platform");
    run(config);

    EXPECT_EQ(nicObject(config).at("Name"), "NIC Temp 24");
}

// A record goes back to what its own configuration says once nothing states a
// value for it: an added property is removed, a removed one put back.
TEST(Overrides, PlatformGoneRestoresTheOriginalValues)
{
    SystemConfiguration config = nicWithPlatform();
    run(config);
    const SystemConfiguration old = config;
    config.erase("platform");

    std::vector<std::string> changed = run(config, old);

    EXPECT_EQ(changed, std::vector<std::string>{"nic"});
    EXPECT_EQ(nicObject(config).at("Name"), "NIC Temp 24");
    EXPECT_EQ(nicRecord(config), "NIC Temp 24");
    EXPECT_TRUE(config.at("nic").overriddenValues.empty());

    SystemConfiguration edited = nicWithPlatform();
    run(edited);
    nicObject(edited).erase("Name1");
    const SystemConfiguration beforeGone = edited;
    edited.erase("platform");

    run(edited, beforeGone);

    EXPECT_EQ(nicRecord(edited), "NIC Temp 24");

    // A property the record did not have is removed again.
    SystemConfiguration drive{
        {"drive", driveBoard("PM9D3a 1", 13)},
        {"platform",
         t22Platform(nlohmann::json::array({driveOverride(
             {{"Thresholds",
               nlohmann::json::array({{{"Index", 1}, {"Value", 80}}})}})}))}};
    run(drive);
    ASSERT_TRUE(
        drive.at("drive").exposesRecords.at(1).json.contains("Thresholds"));
    const SystemConfiguration driveBeforeGone = drive;
    drive.erase("platform");

    run(drive, driveBeforeGone);

    EXPECT_FALSE(
        drive.at("drive").exposesRecords.at(1).json.contains("Thresholds"));
}

// A cached platform that is not found yet still counts as present, so an early
// scan keeps its values and a target found first gets them.
TEST(Overrides, CachedPlatformNotFoundYetStillCountsAsPresent)
{
    SystemConfiguration config = nicWithPlatform();
    run(config);
    const SystemConfiguration last{{"platform", config.at("platform")}};
    const SystemConfiguration old = config;
    config.erase("platform");

    std::vector<std::string> changed = run(config, old, last, {"platform"});

    EXPECT_TRUE(changed.empty());
    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");

    SystemConfiguration restarted{{"nic", nicBoard()}};

    run(restarted, {}, last, {"platform"});

    EXPECT_EQ(nicRecord(restarted), "NIC0_TEMP_C");

    // The platform that is found and cached at once is one instance, not two,
    // also when it is found under another key than the cache has it, as when
    // what its Probe matched has changed.
    SystemConfiguration found = nicWithPlatform();

    run(found, {}, last, {"platform"});

    EXPECT_EQ(nicRecord(found), "NIC0_TEMP_C");

    SystemConfiguration foundUnderAnotherKey = nicWithPlatform();
    const SystemConfiguration cachedBefore{
        {"platform before", found.at("platform")}};

    run(foundUnderAnotherKey, {}, cachedBefore, {"platform before"});

    EXPECT_EQ(nicRecord(foundUnderAnotherKey), "NIC0_TEMP_C");

    // Another platform configuration, or a board that has the platform's name,
    // is not the cached one found again, which therefore still counts.
    for (const EMConfig& found :
         {t22Platform(nlohmann::json::array()),
          makeConfig("Yosemite 4 Platform", "Board", nlohmann::json::array())})
    {
        SystemConfiguration withAnother{{"nic", nicBoard()},
                                        {"another", found}};

        run(withAnother, {}, last, {"platform"});

        EXPECT_EQ(nicRecord(withAnother), "NIC0_TEMP_C") << found.type;
    }
}

// A cached platform that is reported removed was not found again, so its
// values are taken back.
TEST(Overrides, CachedPlatformReportedRemovedRestoresTheOriginalValues)
{
    SystemConfiguration config = nicWithPlatform();
    run(config);
    const SystemConfiguration last{{"platform", config.at("platform")}};
    const SystemConfiguration old = config;
    config.erase("platform");

    std::vector<std::string> changed = run(config, old, last, {});

    EXPECT_EQ(changed, std::vector<std::string>{"nic"});
    EXPECT_EQ(nicRecord(config), "NIC Temp 24");
}

// A platform without Overrides gave no values, and one whose removal was
// already reported has taken them back, so neither makes the records be
// published again.
TEST(Overrides, OnlyACachedPlatformThatStatesOverridesAndIsGoneCountsAsRemoved)
{
    const EMConfig platform = yv4Platform(nlohmann::json::array({nicOverride}));
    const EMConfig plain =
        platformConfig("Yosemite 4 Platform", nlohmann::json::array());
    const SystemConfiguration present{{"platform", platform}};
    const std::unordered_set<std::string> cached{"platform"};

    EXPECT_TRUE(overrides::platformRemoved("platform", platform, {}, cached));
    EXPECT_FALSE(
        overrides::platformRemoved("platform", platform, present, cached));
    EXPECT_FALSE(overrides::platformRemoved("platform", platform, {}, {}));
    EXPECT_FALSE(overrides::platformRemoved("platform", plain, {}, cached));
}

// What was saved is read back only from the cache and a configuration file may
// not state it, so after a restart a platform that did not come back restores
// the values.
TEST(Overrides, SavedValuesComeBackFromTheCacheAndNotFromAFile)
{
    SystemConfiguration written = nicWithPlatform();
    run(written);
    const nlohmann::json json = written.at("nic").toJson();
    EXPECT_FALSE(json.at("Exposes").at(0).contains("OverriddenValues"));
    EXPECT_FALSE(EMConfig::fromJson(json).has_value());

    std::optional<EMConfig> cached = EMConfig::fromJson(json, true);

    if (!cached.has_value())
    {
        FAIL() << "the cached configuration did not parse";
    }
    EXPECT_EQ(cached.value().toJson(), json);
    nlohmann::json withoutApplied = json;
    for (const auto& [key, properties] :
         withoutApplied["OverriddenValues"].items())
    {
        for (const auto& [property, saved] : properties.items())
        {
            saved.erase("Applied");
        }
    }
    EXPECT_FALSE(EMConfig::fromJson(withoutApplied, true).has_value());
    SystemConfiguration config{{"nic", cached.value()}};

    run(config);

    EXPECT_EQ(nicRecord(config), "NIC Temp 24");
}

// Two Overrides of one record that set different properties both apply, since
// neither takes a value from the other.
TEST(Overrides, RecordsWithDifferentPropertiesMerge)
{
    nlohmann::json second = nicOverride;
    second["Name"] = "NIC0 second";
    second["Properties"] = {{"PowerState", "On"}};
    SystemConfiguration config =
        nicWithPlatform(nlohmann::json::array({nicOverride, second}));

    run(config);

    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");
    EXPECT_EQ(nicObject(config).at("PowerState"), "On");
}

// Two overrides that set one property leave no right answer, so neither is
// applied and an error is logged, but the other properties apply.
TEST(Overrides, OnlyAPropertyTwoRecordsSetIsNotApplied)
{
    nlohmann::json second = nicOverride;
    second["Name"] = "NIC0 second";
    second["Properties"] = {{"Name1", "NIC1_TEMP_C"}};
    nlohmann::json third = second;
    third["Name"] = "NIC0 third";
    third["Properties"] = {{"Name1", "NIC2_TEMP_C"}};
    SystemConfiguration config =
        nicWithPlatform(nlohmann::json::array({nicOverride, second, third}));

    run(config);

    EXPECT_EQ(nicRecord(config), "NIC Temp 24");
    EXPECT_EQ(nicObject(config).at("Name"), "NIC0_REMOTE_TEMP_C");
}

// A record without a Name is not published but stays in its configuration,
// where an Override selects it like any other, so an error about it is logged
// without one and the scan goes on.
TEST(Overrides, ErrorAboutARecordWithoutANameDoesNotStopTheScan)
{
    nlohmann::json second = nicOverride;
    second["Name"] = "NIC0 second";
    SystemConfiguration config =
        nicWithPlatform(nlohmann::json::array({nicOverride, second}));
    config.at("nic").exposesRecords.at(0).json.erase("Name");

    EXPECT_NO_THROW(run(config));

    EXPECT_FALSE(config.at("nic").exposesRecords.at(0).json.contains("Name"));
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
    EXPECT_EQ(config.at("copy").exposesRecords.at(0).json.at("Name1"),
              "NIC Temp 24");
}

// A platform configuration describes one system, so two instances of it set
// every property twice and nothing says which instance is right.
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
    SystemConfiguration config = nicWithPlatform();
    run(config);
    nicObject(config).clear();
    config.erase("platform");

    run(config);

    EXPECT_TRUE(config.at("nic").overriddenValues.empty());
}

// Without an Override in the system nothing is rewritten, so the
// configurations stay as they were.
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
        if (value.is_null())
        {
            board.exposesRecords.at(0).json.erase(key);
            continue;
        }
        board.exposesRecords.at(0).json[key] = value;
    }
    SystemConfiguration config{
        {"nic", board},
        {"platform",
         yv4Platform(nlohmann::json::array({thresholdOverride(indexes)}))}};
    run(config);
    return nicObject(config).contains("Thresholds");
}

// Thresholds replace the record's array and each entry's Index names one of
// its sensors (see thresholdsFit).
TEST(Overrides, ThresholdsApplyToTheSensorsOfTheRecord)
{
    EXPECT_TRUE(thresholdsApplied({1, 2}, nlohmann::json::object()));
    EXPECT_TRUE(thresholdsApplied(
        {2}, {{"Name1", nullptr}, {"NamePressure", "Pressure"}}));
    EXPECT_TRUE(thresholdsApplied({3}, {{"NameHumidity", "Humidity"}}));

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

    EXPECT_TRUE(
        config.at("drive").exposesRecords.at(1).json.contains("Thresholds"));
}

// An Index that no sensor of the record has (past its names, after a gap, or 0)
// leaves an entry without a sensor, as does a missing Index, so the record
// keeps the Thresholds it had.
TEST(Overrides, ThresholdsThatDoNotFitTheSensorsAreNotApplied)
{
    EXPECT_FALSE(thresholdsApplied({1, 3}, nlohmann::json::object()));
    EXPECT_FALSE(thresholdsApplied({4}, {{"Name3", "NIC Temp 24 d"}}));
    EXPECT_FALSE(thresholdsApplied({0}, nlohmann::json::object()));

    nlohmann::json record = thresholdOverride({1});
    record["Properties"]["Thresholds"][0].erase("Index");
    SystemConfiguration config =
        nicWithPlatform(nlohmann::json::array({record}));

    run(config);

    EXPECT_FALSE(nicObject(config).contains("Thresholds"));

    // A record without a Name has no first sensor either.
    config = nicWithPlatform(nlohmann::json::array({thresholdOverride({1})}));
    nicObject(config).erase("Name");

    run(config);

    EXPECT_FALSE(nicObject(config).contains("Thresholds"));
}

// Thresholds are judged against the sensors the record has once the names are
// set, so the ones for a sensor that the same Override names apply at once,
// and the ones for a sensor whose name was not applied do not.
TEST(Overrides, ThresholdsFollowTheNamesSetWithThem)
{
    const auto thresholdsWith = [](const std::string& otherName) {
        nlohmann::json record = thresholdOverride({2});
        record["Bus"] = 25;
        record["Properties"]["Name1"] = "NIC1_TEMP_C";
        SystemConfiguration config{
            {"nic", nicBoardAtOtherPosition()},
            {"other", makeConfig("Other", "Board",
                                 {{{"Name", otherName},
                                   {"Type", "TMP421"},
                                   {"Bus", 3},
                                   {"Address", 77}}})},
            {"platform", yv4Platform(nlohmann::json::array({record}))}};
        run(config);
        return nicObject(config).contains("Thresholds");
    };

    EXPECT_TRUE(thresholdsWith("NIC Temp 3"));
    EXPECT_FALSE(thresholdsWith("NIC1_TEMP_C"));
}

// A temp channel that Labels leaves out has no sensor, so thresholds for it
// would replace working ones.
TEST(Overrides, ThresholdsOnlyForChannelsThatLabelsListApply)
{
    const nlohmann::json labels = {{"Labels", {"temp2"}}};

    EXPECT_FALSE(thresholdsApplied({1}, labels));
    EXPECT_TRUE(thresholdsApplied({2}, labels));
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

    // The schema takes an Address only as text such as "0x1f", so the loaded
    // record has to hold the number the selector compares.
    size_t loaded(nlohmann::json overrides)
    {
        for (nlohmann::json& record : overrides)
        {
            record["Address"] = "0x1f";
        }
        return loadedFile(platformFile(overrides));
    }

    static nlohmann::json platformFile(const nlohmann::json& overrides)
    {
        return {{"Name", "Platform"},
                {"Type", "Platform"},
                {"Probe", "TRUE"},
                {"Exposes", nlohmann::json::array()},
                {"Overrides", overrides}};
    }

    size_t loadedFile(const nlohmann::json& file,
                      const std::filesystem::path& schemas = SCHEMA_DIR)
    {
        std::ofstream(dir / "platform.json") << file.dump();
        return Configuration({dir}, schemas).configurations.size();
    }

    std::filesystem::path dir;
};

// A record the schema allows loads, which shows that each test below drops the
// configuration for the one thing it changes.
TEST_F(OverridesFiles, ARecordTheSchemaAllowsLoads)
{
    EXPECT_EQ(loaded(nlohmann::json::array({thresholdOverride({1, 2})})), 1U);
}

// A record the schema rejects drops its configuration when the file is read,
// so a mistake such as a misspelled Properties cannot silently do nothing.
TEST_F(OverridesFiles, ARecordTheSchemaRejectsDropsTheConfiguration)
{
    nlohmann::json noIndex = thresholdOverride({1});
    noIndex["Properties"]["Thresholds"][0].erase("Index");
    nlohmann::json nvmeNoIndex = driveOverride(
        {{"Thresholds",
          {{{"Direction", "greater than"},
            {"Name", "upper critical"},
            {"Severity", 1},
            {"Value", 80}}}}});
    nlohmann::json address = nicOverride;
    address["Properties"]["Address"] = 32;
    nlohmann::json misspelled = nicOverride;
    misspelled["Propertys"] = misspelled["Properties"];
    misspelled.erase("Properties");
    nlohmann::json notASensor = nicOverride;
    notASensor["TargetType"] = "NotASensor";

    for (const nlohmann::json& record :
         {noIndex, nvmeNoIndex, address, misspelled, notASensor})
    {
        EXPECT_EQ(loaded(nlohmann::json::array({record})), 0U) << record;
    }
}

// Every record of the array is checked, so one the schema rejects drops the
// configuration whatever the others say, and so does an Overrides that is not
// an array. A configuration file can also hold an array of configurations,
// each checked the same way.
TEST_F(OverridesFiles, ARecordAmongValidOnesStillDropsTheConfiguration)
{
    nlohmann::json bad = nicOverride;
    bad["TargetType"] = "NotASensor";

    EXPECT_EQ(loaded(nlohmann::json::array({thresholdOverride({1}), bad})), 0U);
    EXPECT_EQ(loadedFile(platformFile(nicOverride)), 0U);
    EXPECT_EQ(loadedFile(nlohmann::json::array(
                  {platformFile(nlohmann::json::array({bad}))})),
              0U);
}

// An Override is checked against a schema read when the file is loaded, so a
// schema directory without it drops the configuration rather than accepting
// every record unchecked.
TEST_F(OverridesFiles, WithoutTheSchemaTheConfigurationIsDropped)
{
    nlohmann::json record = nicOverride;
    record["Address"] = "0x1f";
    const std::filesystem::path schemas = dir.string() + "_schemas";
    std::filesystem::copy(SCHEMA_DIR, schemas,
                          std::filesystem::copy_options::recursive);
    std::filesystem::remove(schemas / "platform" / "overrides.json");

    EXPECT_EQ(
        loadedFile(platformFile(nlohmann::json::array({record})), schemas), 0U);

    std::filesystem::remove_all(schemas);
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

static std::string renamedWithOwnReference(const std::string& reference)
{
    EMConfig board = nicBoard();
    board.exposesRecords.emplace_back(nlohmann::json::object_t{
        {"Name", "Zone"},
        {"Type", "Pid"},
        {"Inputs", {reference}},
        {"Outputs", nlohmann::json::array()}});
    SystemConfiguration config{
        {"nic", board},
        {"platform", yv4Platform(nlohmann::json::array({renameOnly()}))}};
    run(config);
    return nicName(config);
}

// A board can refer to a sensor by a path suffix or by a name a daemon
// derives from the record, so comparing only the literal record name can
// leave a reference behind.
TEST(Overrides, RenameIsNotAppliedWhileTheBoardRefersToTheOldName)
{
    EXPECT_EQ(renamedWithOwnReference("NIC Temp 24"), "NIC Temp 24");
    EXPECT_EQ(renamedWithOwnReference("NIC_Temp_24"), "NIC Temp 24");
    EXPECT_EQ(renamedWithOwnReference("NIC Temp 24 temp1"), "NIC Temp 24");
    EXPECT_EQ(renamedWithOwnReference("temperature/NIC Temp 24"),
              "NIC Temp 24");

    // A new name that is published as the old one leaves the reference with
    // its sensor.
    nlohmann::json published = renameOnly();
    published["Properties"]["Name1"] = "NIC_Temp_24";
    EMConfig board = nicBoard();
    board.exposesRecords.emplace_back(nlohmann::json::object_t{
        {"Name", "Zone"},
        {"Type", "Pid"},
        {"Inputs", {"NIC Temp 24"}},
        {"Outputs", nlohmann::json::array()}});
    SystemConfiguration config{
        {"nic", board},
        {"platform", yv4Platform(nlohmann::json::array({published}))}};
    run(config);
    EXPECT_EQ(nicName(config), "NIC_Temp_24");
}

// A reference that starts with the old name is one to a label of it, unless
// the board has a record with that longer name: then it is that sensor the
// reference means, and the rename leaves nothing behind.
TEST(Overrides, ReferenceToALongerNameOfAnotherRecordDoesNotStopARename)
{
    EMConfig board = nicBoard();
    board.exposesRecords.emplace_back(nlohmann::json::object_t{
        {"Name", "NIC Temp 24 Inlet"},
        {"Type", "TMP75"},
        {"Bus", 24},
        {"Address", 72}});
    board.exposesRecords.emplace_back(nlohmann::json::object_t{
        {"Name", "Zone"},
        {"Type", "Pid"},
        {"Inputs", {"NIC Temp 24 Inlet"}},
        {"Outputs", nlohmann::json::array()}});
    SystemConfiguration config{
        {"nic", board},
        {"platform", yv4Platform(nlohmann::json::array({renameOnly()}))}};

    run(config);

    EXPECT_EQ(nicName(config), "NIC0_TEMP_C");
}

// A shorter prefix must not hide a reference to a longer record name.
TEST(Overrides, ReferenceToALabelStopsARenameWhenAShorterNameAlsoFits)
{
    EMConfig board = nicBoard();
    board.exposesRecords.emplace_back(nlohmann::json::object_t{
        {"Name", "NIC"}, {"Type", "TMP75"}, {"Bus", 24}, {"Address", 72}});
    board.exposesRecords.emplace_back(nlohmann::json::object_t{
        {"Name", "Zone"},
        {"Type", "Pid"},
        {"Inputs", {"NIC Temp 24 Inlet"}},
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
    EXPECT_EQ(config.at("zone").exposesRecords.at(0).json.at("Inputs"),
              nlohmann::json::array({"NIC Temp 24"}));
}

// Only properties the schemas mark as sensor references stop a rename, and
// only a Name key is a rename.
TEST(Overrides, RenameIsAppliedWhenThePropertyIsNotAReference)
{
    EMConfig board = nicBoard();
    board.exposesRecords.emplace_back(nlohmann::json::object_t{
        {"Name", "Zone"}, {"Type", "Pid"}, {"Zones", {"NIC Temp 24"}}});
    SystemConfiguration config{
        {"nic", board},
        {"platform", yv4Platform(nlohmann::json::array({renameOnly()}))}};

    run(config);

    EXPECT_EQ(nicName(config), "NIC0_TEMP_C");

    EMConfig stateBoard = nicBoard();
    stateBoard.exposesRecords.at(0).json["PowerState"] = "Off";
    stateBoard.exposesRecords.emplace_back(nlohmann::json::object_t{
        {"Name", "Zone"},
        {"Type", "Pid"},
        {"Inputs", {"Off"}},
        {"Outputs", nlohmann::json::array()}});
    nlohmann::json state = nicOverride;
    state["Properties"] = {{"PowerState", "On"}};
    SystemConfiguration states{
        {"nic", stateBoard},
        {"platform", yv4Platform(nlohmann::json::array({state}))}};

    run(states);

    EXPECT_EQ(nicObject(states).at("PowerState"), "On");
}

static EMConfig otherSensor(const std::string& name)
{
    return makeConfig(
        "Other", "Board",
        {{{"Name", name}, {"Type", "TMP421"}, {"Bus", 3}, {"Address", 77}}});
}

// A name another record has is not taken, since both sensors would be
// published under it. Names are compared as they are published, so one that
// differs only in spaces and underscores is the same name.
TEST(Overrides, RenameToANameAnotherRecordHasIsNotApplied)
{
    const auto renamed = [](const std::string& wanted, const EMConfig& other) {
        nlohmann::json record = renameOnly();
        record["Properties"]["Name1"] = wanted;
        SystemConfiguration config =
            nicWithPlatform(nlohmann::json::array({record}));
        config.insert_or_assign("other", other);
        run(config);
        return nicName(config);
    };

    EXPECT_EQ(renamed("NIC0_TEMP_C", otherSensor("NIC0_TEMP_C")),
              "NIC Temp 24");
    EXPECT_EQ(renamed("NIC0_TEMP_C", otherSensor("NIC0 TEMP C")),
              "NIC Temp 24");
    EXPECT_EQ(renamed("NIC0 TEMP C", otherSensor("NIC0_TEMP_C")),
              "NIC Temp 24");

    // A pressure or humidity sensor is published among sensors of its own
    // kind, so its name is free for a temperature sensor.
    const EMConfig pressure = makeConfig(
        "Blyth Panel", "Board",
        {{{"Name", "Ambient 1 Temp"},
          {"NamePressure", "NIC0_TEMP_C"},
          {"Type", "DPS310"},
          {"Bus", 7},
          {"Address", 118}}});

    EXPECT_EQ(renamed("NIC0_TEMP_C", pressure), "NIC0_TEMP_C");
}

// A name that an Override adds to a record is a new sensor name as much as a
// changed one, so it is not added when another record has it.
TEST(Overrides, NameAddedToARecordIsNotAppliedWhenAnotherRecordHasIt)
{
    nlohmann::json adds = nicOverride;
    adds["Bus"] = 25;
    adds["Properties"] = {{"Name1", "NIC Temp 24"}};
    SystemConfiguration config{
        {"nic", nicBoard()},
        {"other", nicBoardAtOtherPosition()},
        {"platform", yv4Platform(nlohmann::json::array({adds}))}};

    run(config);

    EXPECT_FALSE(
        config.at("other").exposesRecords.at(0).json.contains("Name1"));
}

static nlohmann::json nameOverride(uint64_t bus, const std::string& name)
{
    nlohmann::json record = nicOverride;
    record["Bus"] = bus;
    record["Properties"] = {{"Name", name}};
    return record;
}

// Entity-manager replaces the hyphen in Slot-1, so both TMP421 records
// on the same board would register the same path and interface twice.
TEST(Overrides, RenameKeepsTheRecordPathFreeOnItsBoard)
{
    SystemConfiguration config =
        nicWithPlatform(nlohmann::json::array({nameOverride(24, "Slot-1")}));
    EMConfig other = nicBoardAtOtherPosition();
    other.exposesRecords.at(0).json.at("Name") = "Slot_1";
    auto& records = config.at("nic").exposesRecords;
    records.push_back(other.exposesRecords.at(0));

    run(config);
    EXPECT_EQ(nicObject(config).at("Name"), "NIC Temp 24");

    records.pop_back();
    config.emplace("other", std::move(other));
    run(config);
    EXPECT_EQ(nicObject(config).at("Name"), "Slot-1");
}

// The names of the NIC at bus 24 and of the one at bus 25 once the platform
// has stated both.
static std::pair<std::string, std::string> renamedPair(
    const std::string& first, const std::string& second,
    const std::string& keyOfFirst = "nic", const EMConfig* third = nullptr)
{
    EMConfig nic = nicBoard();
    nic.exposesRecords.at(0).json.erase("Name1");
    SystemConfiguration config{
        {keyOfFirst, nic},
        {"other", nicBoardAtOtherPosition()},
        {"platform",
         yv4Platform(nlohmann::json::array(
             {nameOverride(24, first), nameOverride(25, second)}))}};
    if (third != nullptr)
    {
        config.insert_or_assign("third", *third);
    }
    run(config);
    return {config.at(keyOfFirst)
                .exposesRecords.at(0)
                .json.at("Name")
                .get<std::string>(),
            config.at("other")
                .exposesRecords.at(0)
                .json.at("Name")
                .get<std::string>()};
}

// A name is judged against the names the other records end up with and not
// the ones they have now, so two records can exchange names, and a record can
// take the name another one gives up whichever of the two configurations is
// stored first.
TEST(Overrides, RenamesAreDecidedTogether)
{
    using Names = std::pair<std::string, std::string>;

    EXPECT_EQ(renamedPair("NIC Temp 25", "NIC Temp 24"),
              Names("NIC Temp 25", "NIC Temp 24"));
    EXPECT_EQ(renamedPair("NIC Temp 25", "NIC1_TEMP_C"),
              Names("NIC Temp 25", "NIC1_TEMP_C"));
    EXPECT_EQ(renamedPair("NIC Temp 25", "NIC1_TEMP_C", "z"),
              Names("NIC Temp 25", "NIC1_TEMP_C"));
}

// A name that is not applied leaves its record with the old one, so a record
// that was to get that old name keeps its own too, and two records that are to
// get the same name both keep theirs, since neither is more right.
TEST(Overrides, RenameThatIsNotAppliedHoldsBackTheOnesThatDependOnIt)
{
    using Names = std::pair<std::string, std::string>;
    const EMConfig taken = otherSensor("NIC1_TEMP_C");

    EXPECT_EQ(renamedPair("NIC Temp 25", "NIC1_TEMP_C", "nic", &taken),
              Names("NIC Temp 24", "NIC Temp 25"));
    EXPECT_EQ(renamedPair("NIC0_TEMP_C", "NIC0_TEMP_C"),
              Names("NIC Temp 24", "NIC Temp 25"));
}

// An expression could match a path that entity-manager cannot predict,
// so even an expression in another configuration blocks a rename.
// A path suffix with a sensor name still lets us check the name.
TEST(Overrides, RenameIsNotAppliedWhileAReferenceIsNotAName)
{
    const auto renamed = [](const std::string& reference) {
        SystemConfiguration config =
            renameWith("zone", referrer("Zone", {reference}));
        run(config);
        return nicName(config);
    };

    EXPECT_EQ(renamed("DIMM [ABC]\\d+ CPU1"), "NIC Temp 24");
    EXPECT_EQ(renamed("temperature.NIC_Temp_24"), "NIC Temp 24");
    EXPECT_EQ(renamed("temperature//CPU_Temp"), "NIC Temp 24");
    EXPECT_EQ(renamed("/CPU_Temp"), "NIC Temp 24");
    EXPECT_EQ(renamed("CPU_Temp/"), "NIC Temp 24");
    EXPECT_EQ(renamed(""), "NIC Temp 24");
    EXPECT_EQ(renamed("NIC0_TEMP_C"), "NIC0_TEMP_C");
    EXPECT_EQ(renamed("temperature/CPU Temp"), "NIC0_TEMP_C");
}

// A rename is decided again each time, so a record that appears with the
// name takes it back from the NIC, and the NIC gets it again once that record
// is gone.
TEST(Overrides, RenameFollowsASensorThatLaterAppearsAndGoes)
{
    SystemConfiguration config = renameWith("zone", referrer("Zone", {}));
    run(config);
    ASSERT_EQ(nicName(config), "NIC0_TEMP_C");

    SystemConfiguration old = config;
    config.insert_or_assign("other", otherSensor("NIC0_TEMP_C"));
    run(config, old);
    EXPECT_EQ(nicName(config), "NIC Temp 24");

    old = config;
    config.erase("other");
    run(config, old);
    EXPECT_EQ(nicName(config), "NIC0_TEMP_C");
}

// A selector written as text must match numbers after template expansion.
TEST(Overrides, SelectorWrittenAsTextIsComparedAsNumbers)
{
    nlohmann::json written = nicOverride;
    written["Address"] = "0x1f";
    written["Bus"] = "24";

    EMConfig parsed = yv4Platform(nlohmann::json::array({written}));

    ASSERT_EQ(parsed.overrides.size(), 1U);
    EXPECT_EQ(parsed.overrides.at(0).bus, 24U);
    EXPECT_EQ(parsed.overrides.at(0).address, 31U);

    SystemConfiguration config{{"nic", nicBoard()}, {"platform", parsed}};

    run(config);

    EXPECT_EQ(nicRecord(config), "NIC0_TEMP_C");
}

// The configuration is saved as JSON and read back from it, so what an
// Override says has to survive that.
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

// A configuration with no Override writes no Overrides key, so what is saved
// for a system without them does not change.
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

    nlohmann::json negativeBus = nicOverride;
    negativeBus["Bus"] = -1;
    EXPECT_FALSE(parses(negativeBus));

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
    {
        // Claim the name before EntityManager starts watching NameOwnerChanged.
        // Otherwise a rescan can remove the boards injected by the test.
        bus.request_name("xyz.openbmc_project.Logging");
    }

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

    template <typename T>
    T waitForReply(const std::shared_ptr<std::optional<T>>& result,
                   const std::string& method)
    {
        for (int i = 0; !result->has_value() && i < 100; i++)
        {
            busIo.run_one_for(std::chrono::milliseconds(100));
        }
        if (!result->has_value())
        {
            throw std::runtime_error("Timed out waiting for " + method);
        }
        return result->value();
    }

    // Use the published methods so the tests exercise their callbacks.
    template <typename... Args>
    boost::system::error_code tryCall(
        const sdbusplus::object_path& path, const std::string& interface,
        const std::string& method, const Args&... args)
    {
        auto result =
            std::make_shared<std::optional<boost::system::error_code>>();
        bus->async_method_call(
            [result](const boost::system::error_code& ec) { *result = ec; },
            bus->get_unique_name(), path, interface, method, args...);
        return waitForReply(result, method);
    }

    template <typename... Args>
    void call(const sdbusplus::object_path& path, const std::string& interface,
              const std::string& method, const Args&... args)
    {
        const auto ec = tryCall(path, interface, method, args...);
        EXPECT_FALSE(ec) << ec.message();
    }

    void addSensor(const std::string& name, uint64_t bus)
    {
        call(nicPath, "xyz.openbmc_project.AddObject", "AddObject",
             std::map<std::string, std::variant<std::string, uint64_t>>{
                 {"Name", name},
                 {"Type", std::string{"TMP421"}},
                 {"Bus", bus},
                 {"Address", std::string{"0x1f"}}});
    }

    template <typename Value>
    void set(const sdbusplus::object_path& path, const std::string& type,
             const std::string& property, const Value& value)
    {
        call(path, "org.freedesktop.DBus.Properties", "Set",
             "xyz.openbmc_project.Configuration." + type, property,
             std::variant<Value>(value));
    }

    template <typename Value>
    void expectFailedNicWrite(const sdbusplus::object_path& path,
                              const std::string& type,
                              const std::string& property, const Value& value)
    {
        const auto interfaces = em.dbus_interface.getDeviceInterfaces(
            em.systemConfiguration.at("nic"));
        ASSERT_FALSE(interfaces.empty());
        std::filesystem::remove_all(cacheDir);
        std::ofstream(cacheDir) << "blocked";
        EXPECT_TRUE(tryCall(path, "org.freedesktop.DBus.Properties", "Set",
                            "xyz.openbmc_project.Configuration." + type,
                            property, std::variant<Value>(value)));
        runPosted();
        for (const auto& iface : interfaces)
        {
            EXPECT_FALSE(iface.expired());
        }
    }

    void scanNicBehindADeletedSlot();
    void expectValuesWentBackToTheNic();

    // poll() leaves io stopped once it runs out of work, which would keep
    // what a later step posts from running.
    void runPosted()
    {
        io.restart();
        io.poll();
    }

    const sdbusplus::object_path nicPath{
        "/xyz/openbmc_project/inventory/system/board/OCP_CX7_NIC_24"};

    sdbusplus::bus_t logBus = sdbusplus::bus::new_bus();
    FakeLogging logging{logBus};
    std::atomic<bool> stop = false;
    std::thread logThread;

    boost::asio::io_context busIo;
    std::shared_ptr<sdbusplus::asio::connection> bus =
        std::make_shared<sdbusplus::asio::connection>(
            busIo, sdbusplus::bus::new_default_user());
    boost::asio::io_context io;
    // Delete fails unless it can save the configuration, and a reference is
    // only known as one from the schemas.
    std::filesystem::path cacheDir =
        std::filesystem::temp_directory_path() /
        ("em_overrides_scan_" + std::to_string(getpid()));
    EntityManager em{bus, io, {}, SCHEMA_DIR, cacheDir};
};

OverridesScan::OverridesScan()
{
    std::filesystem::create_directories(cacheDir);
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
    std::filesystem::remove_all(cacheDir);
}

void OverridesScan::scan(const SystemConfiguration& found,
                         const SystemConfiguration& old)
{
    em.systemConfiguration = found;
    em.onScanComplete(0, old, {});
    runPosted();
}

void OverridesScan::scanNicBehindADeletedSlot()
{
    EMConfig board = nicBoard();
    board.exposesRecords.emplace(
        board.exposesRecords.begin(),
        nlohmann::json::object_t{{"Name", "Zone"},
                                 {"Type", "Pid"},
                                 {"Inputs", nlohmann::json::array()},
                                 {"Outputs", nlohmann::json::array()}});
    scan({{"nic", board},
          {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}},
         {});
    call(nicPath / "Zone", "xyz.openbmc_project.Configuration.Pid", "Delete");
    runPosted();
}

void OverridesScan::expectValuesWentBackToTheNic()
{
    const EMConfig& nic = em.systemConfiguration.at("nic");
    EXPECT_EQ(nic.exposesRecords.at(0).json.at("Name"), "Added");
    EXPECT_FALSE(nic.exposesRecords.at(0).json.contains("Name1"));
    EXPECT_EQ(nic.exposesRecords.at(1).json.at("Name"), "NIC Temp 24");
    EXPECT_EQ(nic.exposesRecords.at(1).json.at("Name1"), "NIC Temp 24");
    EXPECT_TRUE(nic.overriddenValues.empty());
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

static nlohmann::json::object_t pidWithSensorInput()
{
    return {{"Name", "Zone"},
            {"Type", "Pid"},
            {"Class", "temp"},
            {"FFGainCoefficient", 0.0},
            {"FFOffCoefficient", 0.0},
            {"ICoefficient", 0.0},
            {"ILimitMax", 100.0},
            {"ILimitMin", 0.0},
            {"OutLimitMax", 100.0},
            {"OutLimitMin", 0.0},
            {"SlewNeg", 0.0},
            {"SlewPos", 0.0},
            {"Zones", {"Zone 1"}},

            {"PCoefficient", 1.0},
            {"Inputs", {"NIC Temp 24"}},
            {"Outputs", nlohmann::json::array()}};
}

TEST_F(OverridesScan, FailedReferenceWriteKeepsTheNameAndInputs)
{
    if constexpr (!EM_CACHE_CONFIGURATION)
    {
        GTEST_SKIP() << "No cache to fail";
    }
    EMConfig board = nicBoard();
    board.exposesRecords.emplace_back(pidWithSensorInput());
    scan({{"nic", board},
          {"platform", yv4Platform(nlohmann::json::array({renameOnly()}))}},
         {});
    ASSERT_EQ(nicName(em.systemConfiguration), "NIC Temp 24");
    expectFailedNicWrite(nicPath / "Zone", "Pid", "Inputs",
                         std::vector<std::string>{});
    EXPECT_EQ(nicName(em.systemConfiguration), "NIC Temp 24");
    const auto& nic = em.systemConfiguration.at("nic");
    EXPECT_TRUE(nic.clearedReferences.empty());
    EXPECT_EQ(nic.exposesRecords.at(1).json.at("Inputs"),
              nlohmann::json::array({"NIC Temp 24"}));
}

TEST_F(OverridesScan, FailedMoveKeepsTheOverriddenRecord)
{
    if constexpr (!EM_CACHE_CONFIGURATION)
    {
        GTEST_SKIP() << "No cache to fail";
    }
    scanNicBehindADeletedSlot();
    addSensor("Twin", 25);
    runPosted();
    const auto before = em.systemConfiguration.at("nic").toJson();
    expectFailedNicWrite(nicPath / "Twin", "TMP421", "Bus", 24.0);
    EXPECT_EQ(em.systemConfiguration.at("nic").toJson(), before);

    std::filesystem::remove(cacheDir);
    set(nicPath / "Twin", "TMP421", "Bus", 24.0);
    EXPECT_EQ(
        em.systemConfiguration.at("nic").exposesRecords.at(1).json.at("Name"),
        "NIC Temp 24");
}

TEST_F(OverridesScan, AddObjectBeforePublicationDoesNotPublishTheNicTwice)
{
    scan({{"other", makeConfig("Other", "Board",
                               {{{"Name", "Other FRU"},
                                 {"Type", "EEPROM"},
                                 {"Bus", 9},
                                 {"Address", 80}}})}},
         {});
    const SystemConfiguration old = em.systemConfiguration;
    em.systemConfiguration.insert_or_assign("nic", nicBoard());
    em.systemConfiguration.insert_or_assign(
        "platform", yv4Platform(nlohmann::json::array({nicOverride})));
    em.onScanComplete(0, old, {});

    // Add a second match before publication so the NIC needs its old name.
    call(sdbusplus::object_path(
             "/xyz/openbmc_project/inventory/system/board/Other"),
         "xyz.openbmc_project.AddObject", "AddObject",
         std::map<std::string, std::variant<std::string, uint64_t>>{
             {"Name", std::string{"Twin"}},
             {"Type", std::string{"TMP421"}},
             {"Bus", uint64_t{24}},
             {"Address", std::string{"0x1f"}}});
    runPosted();

    EXPECT_EQ(nicRecord(em.systemConfiguration), "NIC Temp 24");
    const auto names = published("nic");
    std::set<std::pair<std::string, std::string>> interfaces;
    for (const auto& weak : em.dbus_interface.getDeviceInterfaces(
             em.systemConfiguration.at("nic")))
    {
        if (auto iface = weak.lock())
        {
            EXPECT_TRUE(interfaces
                            .emplace(iface->get_object_path().str,
                                     iface->get_interface_name())
                            .second);
        }
    }
    EXPECT_TRUE(std::ranges::contains(names, "NIC_Temp_24"));
    EXPECT_FALSE(std::ranges::contains(names, "NIC0_REMOTE_TEMP_C"));
}

// A platform found in a later scan than the NIC changes the NIC's name, so the
// NIC is published again under it.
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
    if constexpr (!EM_CACHE_CONFIGURATION)
    {
        EXPECT_TRUE(logging.created().empty());
        return;
    }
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

// A platform that only the cache has, and no scan found again, is removed, and
// the NIC goes back to the name its own configuration gave it.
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
    em.reapplyOverrides();
    runPosted();

    std::vector<std::string> names = published("nic");
    EXPECT_TRUE(std::ranges::contains(names, "NIC_Temp_24"));
    EXPECT_FALSE(std::ranges::contains(names, "NIC0_REMOTE_TEMP_C"));
}

// AddObject changes the records without a scan following, so the platform's
// values are set before the method saves the configuration and publishes the
// record, which appears under the platform's name.
TEST_F(OverridesScan, RecordAddedAtRuntimeGetsTheValues)
{
    scan({{"nic", makeConfig("OCP CX7 NIC 24", "Board",
                             {{{"Name", "NIC FRU 24"},
                               {"Type", "EEPROM"},
                               {"Bus", 24},
                               {"Address", 80}}})},
          {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}},
         {});

    addSensor("NIC Temp 24", 24);

    EXPECT_EQ(
        em.systemConfiguration.at("nic").exposesRecords.at(1).json.at("Name"),
        "NIC0_REMOTE_TEMP_C");
    // The record is not published under the name it was given first, which
    // a sensor daemon would see as a sensor that comes and goes.
    for (bool boardPublishedAgain : {false, true})
    {
        if (boardPublishedAgain)
        {
            runPosted();
        }
        std::vector<std::string> names = published("nic");
        EXPECT_TRUE(std::ranges::contains(names, "NIC0_REMOTE_TEMP_C"));
        EXPECT_FALSE(std::ranges::contains(names, "NIC_Temp_24"));
    }
}

// A client can release a sensor name without deleting the record that
// refers to it. No scan follows the write to correct a stale name.
TEST_F(OverridesScan, WritingInputsReconsidersTheRenameBeforeSaving)
{
    EMConfig board = nicBoard();
    board.exposesRecords.emplace_back(pidWithSensorInput());
    scan({{"nic", board},
          {"platform", yv4Platform(nlohmann::json::array({renameOnly()}))}},
         {});
    ASSERT_EQ(nicName(em.systemConfiguration), "NIC Temp 24");

    const auto changeInput = [&](const std::vector<std::string>& inputs,
                                 const std::string& expected) {
        set(nicPath / "Zone", "Pid", "Inputs", inputs);
        runPosted();
        EXPECT_EQ(nicName(em.systemConfiguration), expected);
        if constexpr (!EM_CACHE_CONFIGURATION)
        {
            return;
        }
        std::ifstream file{cacheDir / "system.json"};
        ASSERT_TRUE(file.is_open());
        const auto cached = nlohmann::json::parse(file);
        const auto& records = cached.at("nic").at("Exposes");
        EXPECT_EQ(records.at(0).at("Name1"), expected);
        EXPECT_EQ(records.at(1).at("Inputs"), nlohmann::json(inputs));
    };
    changeInput({"Other"}, "NIC0_TEMP_C");
    changeInput({"NIC Temp 24"}, "NIC Temp 24");
    changeInput({}, "NIC0_TEMP_C");
    // Only Inputs was cleared by the client. Outputs was empty in the
    // file and must not appear just because the board was published again.
    const auto get = [&](const std::string& field) {
        return tryCall(
            nicPath / "Zone", "org.freedesktop.DBus.Properties", "Get",
            std::string{"xyz.openbmc_project.Configuration.Pid"}, field);
    };
    EXPECT_FALSE(get("Inputs"));
    EXPECT_TRUE(get("Outputs"));
    const auto& nic = em.systemConfiguration.at("nic");
    const auto reloaded = EMConfig::fromJson(nic.toJson(), true);
    if (!reloaded.has_value())
    {
        FAIL() << "the cached configuration did not parse";
    }
    EXPECT_TRUE(reloaded->clearedReferences.empty());
    changeInput({"NIC Temp 24"}, "NIC Temp 24");
    EXPECT_TRUE(em.systemConfiguration.at("nic").clearedReferences.empty());
    changeInput({}, "NIC0_TEMP_C");
    call(nicPath / "Zone", "xyz.openbmc_project.Configuration.Pid", "Delete");
    runPosted();
    EXPECT_TRUE(em.systemConfiguration.at("nic").clearedReferences.empty());
}

// Delete changes the records without a scan following as well: once the
// record that referred to the old name is gone, nothing holds the name back.
TEST_F(OverridesScan, RecordDeletedAtRuntimeNoLongerHoldsANameBack)
{
    EMConfig board = nicBoard();
    board.exposesRecords.emplace_back(nlohmann::json::object_t{
        {"Name", "Zone"},
        {"Type", "Pid"},
        {"Inputs", {"NIC Temp 24"}},
        {"Outputs", nlohmann::json::array()}});
    scan({{"nic", board},
          {"platform", yv4Platform(nlohmann::json::array({renameOnly()}))}},
         {});
    ASSERT_EQ(nicName(em.systemConfiguration), "NIC Temp 24");

    call(nicPath / "Zone", "xyz.openbmc_project.Configuration.Pid", "Delete");
    runPosted();

    EXPECT_EQ(nicName(em.systemConfiguration), "NIC0_TEMP_C");
}

// While a scan is in progress it is the scan that knows which configurations
// are published, so what changes then gets its values at once and is
// published again by the scan when it completes, and not before.
TEST_F(OverridesScan, ChangeDuringAScanIsPublishedByTheScan)
{
    em.lastConfig = {
        {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}};
    em.cachedBaseline = {"platform"};
    scan({{"nic", nicBoard()}}, {});
    const SystemConfiguration old = em.systemConfiguration;
    em.cachedBaseline.clear();

    em.propertiesChangedInProgress = true;
    em.reapplyOverrides();
    runPosted();

    EXPECT_EQ(nicRecord(em.systemConfiguration), "NIC Temp 24");
    EXPECT_TRUE(std::ranges::contains(published("nic"), "NIC0_REMOTE_TEMP_C"));

    em.onScanComplete(0, old, {});
    runPosted();

    EXPECT_TRUE(std::ranges::contains(published("nic"), "NIC_Temp_24"));
}

TEST_F(OverridesScan, WriteBeforePublicationStillUpdatesAnExistingBoard)
{
    scan({{"nic", nicBoard()},
          {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}},
         {});
    const auto old = em.systemConfiguration;
    em.onScanComplete(0, old, {});
    addSensor("Twin", 24);
    runPosted();
    const auto names = published("nic");
    EXPECT_TRUE(std::ranges::contains(names, "NIC_Temp_24"));
    EXPECT_FALSE(std::ranges::contains(names, "NIC0_REMOTE_TEMP_C"));
}

// A move must restore the values saved for the old position, even when a
// different property of the record was edited there at runtime.
TEST_F(OverridesScan, RecordMovedAtRuntimeGivesTheValuesBack)
{
    scan({{"nic", makeConfig("OCP CX7 NIC 24", "Board",
                             {{{"Name", "NIC FRU 24"},
                               {"Type", "EEPROM"},
                               {"Bus", 24},
                               {"Address", 80}}})},
          {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}},
         {});
    addSensor("NIC Temp 24", 24);
    const auto record = [&]() -> const auto& {
        return em.systemConfiguration.at("nic").exposesRecords.at(1).json;
    };
    const sdbusplus::object_path path = nicPath / "NIC0_REMOTE_TEMP_C";
    ASSERT_EQ(record().at("Name"), "NIC0_REMOTE_TEMP_C");

    // Restating the same position must not discard a runtime edit, even
    // when the address is written in another base.
    set(path, "TMP421", "Name1", std::string{"edited"});
    ASSERT_EQ(record().at("Name1"), "edited");
    set(path, "TMP421", "Bus", 24.0);
    EXPECT_EQ(record().at("Name1"), "edited");
    set(path, "TMP421", "Address", std::string{"31"});
    EXPECT_EQ(record().at("Name1"), "edited");

    EXPECT_TRUE(tryCall(path, "org.freedesktop.DBus.Properties", "Set",
                        std::string{"xyz.openbmc_project.Configuration.TMP421"},
                        std::string{"Type"}, std::variant<std::string>{"Pid"}));
    EXPECT_EQ(record().at("Type"), "TMP421");
    EXPECT_EQ(record().at("Name1"), "edited");

    const auto expectValuesGoBackAndReturn = [&](const std::string& property,
                                                 const auto& moved,
                                                 const auto& back) {
        set(path, "TMP421", property, moved);
        EXPECT_EQ(record().at("Name"), "NIC Temp 24") << property;
        EXPECT_FALSE(record().contains("Name1")) << property;
        EXPECT_TRUE(em.systemConfiguration.at("nic").overriddenValues.empty())
            << property;

        set(path, "TMP421", property, back);
        EXPECT_EQ(record().at("Name"), "NIC0_REMOTE_TEMP_C") << property;
    };
    expectValuesGoBackAndReturn("Bus", 25.0, 24.0);
    expectValuesGoBackAndReturn("Address", std::string{"0x20"},
                                std::string{"0x1f"});
    expectValuesGoBackAndReturn("Type", std::string{"TMP75"},
                                std::string{"TMP421"});

    runPosted();
    EXPECT_TRUE(std::ranges::contains(published("nic"), "NIC0_REMOTE_TEMP_C"));
}

// A record that was added can be written and deleted until a restart, also
// once its configuration was published again for the platform's values. A
// name that goes back when the record is moved is not one the Overrides set in
// that call, and the record is still published under its own name again.
TEST_F(OverridesScan, RecordAddedAtRuntimeStaysWritableWhenPublishedAgain)
{
    scan({{"nic", makeConfig("OCP CX7 NIC 24", "Board",
                             {{{"Name", "NIC FRU 24"},
                               {"Type", "EEPROM"},
                               {"Bus", 24},
                               {"Address", 80}}})},
          {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}},
         {});
    addSensor("NIC Temp 24", 24);
    runPosted();

    set(nicPath / "NIC0_REMOTE_TEMP_C", "TMP421", "Bus", 25.0);
    runPosted();

    const EMConfig& nic = em.systemConfiguration.at("nic");
    EXPECT_EQ(nic.exposesRecords.at(1).json.at("Name"), "NIC Temp 24");
    std::vector<std::string> names = published("nic");
    EXPECT_TRUE(std::ranges::contains(names, "NIC_Temp_24"));
    EXPECT_FALSE(std::ranges::contains(names, "NIC0_REMOTE_TEMP_C"));

    call(nicPath / "NIC_Temp_24", "xyz.openbmc_project.Configuration.TMP421",
         "Delete");

    EXPECT_TRUE(nic.exposesRecords.at(1).deleted());
    EXPECT_FALSE(nic.addedAtRuntime.contains(1));
}

// A second record at the position of one that holds the platform's values makes
// the Override select two, whether it is added there or moved there. It sits in
// a deleted slot before the record the values were written to, and they still
// go back to that one and not to the first of the two.
TEST_F(OverridesScan, RecordAddedOntoAnotherTakesNothingFromIt)
{
    scanNicBehindADeletedSlot();

    addSensor("Added", 24);

    expectValuesWentBackToTheNic();
}

TEST_F(OverridesScan, RecordMovedOntoAnotherTakesNothingFromIt)
{
    scanNicBehindADeletedSlot();
    addSensor("Added", 9);
    ASSERT_EQ(
        em.systemConfiguration.at("nic").exposesRecords.at(1).json.at("Name"),
        "NIC0_REMOTE_TEMP_C");

    set(nicPath / "Added", "TMP421", "Bus", 24.0);

    expectValuesWentBackToTheNic();
}

// An object below a record may have a property with one of the three names,
// which selects nothing, so writing it leaves the record as it is, a value
// that was edited at runtime included.
TEST_F(OverridesScan, PropertyOfAnObjectBelowARecordIsNotASelector)
{
    EMConfig board = nicBoard();
    board.exposesRecords.at(0).json["Thresholds"] = nlohmann::json::array(
        {{{"Direction", "greater than"},
          {"Name", "upper critical"},
          {"Severity", 1},
          {"Value", 100},
          {"Address", 1}}});
    scan({{"nic", board},
          {"platform", yv4Platform(nlohmann::json::array({nicOverride}))}},
         {});
    nlohmann::json::object_t& record =
        em.systemConfiguration.at("nic").exposesRecords.at(0).json;
    record["Name1"] = "edited";

    // Address is not a valid threshold field, so the schema check
    // rejects this synthetic property before it can affect a selector.
    const auto error = tryCall(
        nicPath / "NIC0_REMOTE_TEMP_C", "org.freedesktop.DBus.Properties",
        "Set",
        std::string{"xyz.openbmc_project.Configuration.TMP421.Thresholds0"},
        std::string{"Address"}, std::variant<double>{2.0});
    EXPECT_TRUE(error);
    EXPECT_EQ(record.at("Thresholds").at(0).at("Address"), 1);
    EXPECT_EQ(record.at("Name1"), "edited");
}
