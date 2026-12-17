#include "entity_manager/perform_scan.hpp"
#include "entity_manager/probe_parser.hpp"
#include "entity_manager/topology.hpp"
#include "exposes_records.hpp"
#include "utils.hpp"

#include <unistd.h>

#include <boost/asio/io_context.hpp>
#include <nlohmann/json.hpp>
#include <sdbusplus/asio/connection.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

using json = nlohmann::json;

static json resolveExposes(EMConfig record)
{
    DBusObject dbusObject = {{"", {}}};
    SystemConfiguration configuration;
    std::optional<std::string> replaceStr;

    scan::detail::applyTemplatesAndExposeActions(
        record.name, record, dbusObject, 1, replaceStr, configuration);
    return record.toJson();
}

static EMConfig bindingConfig()
{
    EMConfig record;
    record.name = "Test Board";
    record.type = "Board";
    record.probeStmt = {"TRUE"};
    record.exposesRecords = toRecords(
        {{{"Name", "Fan $index"},
          {"Type", "AspeedFan"},
          {"BindConnector", "Connector $index"}},
         {{"Name", "Connector $index"},
          {"Type", "IntelFanConnector"},
          {"Status", "disabled"},
          {"Pwm", 0},
          {"Tachs", json::array({0})},
          {"PwmName", "PWM $index"}}});
    return record;
}

TEST(ExposeActions, BindsTemplatedNameWithinSameConfiguration)
{
    const json resolved = resolveExposes(bindingConfig());
    const auto& fan = resolved.at("Exposes").at(0);

    ASSERT_TRUE(fan.contains("Connector"));
    EXPECT_EQ(fan.at("Connector").at("Name"), "Connector 1");
    EXPECT_EQ(fan.at("Connector").at("PwmName"), "PWM 1");
}

TEST(ExposeActions, ResolvesPropertiesInsertedByBind)
{
    EMConfig record = bindingConfig();
    record.exposesRecords.at(0).json["BindConnector"] = "Connector";
    record.exposesRecords.at(1).json["Name"] = "Connector";
    record.exposesRecords.at(1).json["PwmName"] = "PWM $index $unresolved";
    const json resolved = resolveExposes(record);
    const auto& fan = resolved.at("Exposes").at(0);

    ASSERT_TRUE(fan.contains("Connector"));
    EXPECT_EQ(fan.at("Connector").at("PwmName"), "PWM 1 ");
}

TEST(TemplateFields, PreservesTopLevelType)
{
    const DBusObject dbusObject = {
        {"xyz.openbmc_project.FruDevice",
         {{"BUS", uint64_t{48}}, {"BOARD_TYPE", std::string("Board")}}}};
    // Include invalid types to ensure scanning neither expands nor strips them.
    const std::vector<std::string> types = {
        "Board",    "Cable",       "Chassis",     "Cpu",
        "Dimm",     "NVMe",        "PowerSupply", "Valve",
        "Platform", "$BOARD_TYPE", "$index",      "Board $missing"};

    for (const std::string& type : types)
    {
        SCOPED_TRACE(type);
        EMConfig record;
        record.name = "Test Board";
        record.type = type;
        record.probeStmt = {"TRUE"};
        record.exposesRecords = toRecords(
            {{{"Name", "Sensor $index"}, {"Type", "TMP75"}, {"Bus", "$bus"}}});
        SystemConfiguration configuration;
        std::optional<std::string> replaceStr;

        scan::detail::applyTemplatesAndExposeActions(
            record.name, record, dbusObject, 2, replaceStr, configuration);

        const json resolved = record.toJson();
        EXPECT_EQ(record.type, type);
        EXPECT_EQ(resolved.at("Type"), type);
        EXPECT_EQ(configuration.at(record.name).type, type);
        EXPECT_EQ(resolved.at("Exposes").at(0).at("Name"), "Sensor 2");
        EXPECT_EQ(resolved.at("Exposes").at(0).at("Bus"), 48);
    }
}

TEST(TemplateFields, PreservesProbeStatements)
{
    const json probes = json::array(
        {"FOUND('Carrier $bus $index')", "AND",
         "xyz.openbmc_project.FruDevice({'BOARD_PRODUCT_NAME': '^Board$'})",
         "AND", "FOUND('Clemente HDD Carrier $bus - 25 % 11')"});
    const DBusObject dbusObject = {
        {"xyz.openbmc_project.FruDevice", {{"BUS", uint64_t{48}}}}};

    for (const json& probe : {probes, {probes.at(0)}})
    {
        for (std::optional<std::string> replaceStr :
             std::vector<std::optional<std::string>>{std::nullopt,
                                                     std::string("test")})
        {
            const json input = {
                {"Name", "Test Board"},
                {"Type", "Board"},
                {"Probe", probe},
                {"Exposes", json::array({{{"Name", "Sensor $index"},
                                          {"Type", "TMP75"},
                                          {"Bus", "$bus"}}})}};
            auto record = EMConfig::fromJson(input);
            if (!record.has_value())
            {
                throw std::invalid_argument("could not parse config");
            }
            const auto originalStatements = record->probeStmt;
            const auto originalProbe =
                probe::parseProbeCommand(originalStatements);
            if (!originalProbe.has_value())
            {
                throw std::invalid_argument("did not parse");
            }
            SystemConfiguration configuration;

            scan::detail::applyTemplatesAndExposeActions(
                record->name, *record, dbusObject, 2, replaceStr,
                configuration);

            const json resolved = record->toJson();
            EXPECT_EQ(record->probeStmt, originalStatements);
            EXPECT_EQ(resolved.at("Probe"), probe);
            const auto resolvedProbe =
                probe::parseProbeCommand(record->probeStmt);
            if (!resolvedProbe.has_value())
            {
                throw std::invalid_argument("did not parse");
            }
            EXPECT_EQ(resolved.at("Type"), "Board");
            EXPECT_EQ(resolved.at("Exposes").at(0).at("Name"), "Sensor 2");
            EXPECT_EQ(resolved.at("Exposes").at(0).at("Bus"), 48);
        }
    }
}

TEST(ExposeActions, SkipsDeletedSlotsAndRetainsDisabledBindingTemplates)
{
    SystemConfiguration configuration;
    EMConfig& cached = configuration["cached"];
    const json connector = {{"Name", "Connector"},
                            {"Type", "IntelFanConnector"},
                            {"Status", "disabled"},
                            {"Pwm", 0},
                            {"Tachs", json::array({0})}};
    cached.exposesRecords = toRecords({{}, connector.get<json::object_t>()});
    EMConfig record;
    record.name = "Fan board";
    record.exposesRecords = toRecords({{{"Name", "Fan"},
                                        {"Type", "AspeedFan"},
                                        {"BindConnector", "Connector"}}});
    const DBusObject dbusObject = {{"", {}}};
    std::optional<std::string> replaceStr;

    scan::detail::applyTemplatesAndExposeActions("fan", record, dbusObject, 1,
                                                 replaceStr, configuration);

    EXPECT_TRUE(configuration.at("cached").exposesRecords.at(0).json.empty());
    EXPECT_EQ(record.exposesRecords.at(0).json.at("Connector").at("Name"),
              "Connector");
    EXPECT_EQ(configuration.at("cached").exposesRecords.at(1).json.at("Status"),
              "okay");
}

static EMConfig namedConfig(const std::string& name)
{
    EMConfig config;
    config.name = name;
    return config;
}

static void recordScanCompletion(size_t& completions)
{
    ++completions;
}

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

// Configuration is built from the directories EntityManager is given, so a
// board file placed in one is loaded.
TEST(PerformScan, LoadsSingleBoardFromDirectory)
{
    boost::asio::io_context io;
    auto bus = std::make_shared<sdbusplus::asio::connection>(
        io, sdbusplus::bus::new_default_user());

    const auto dir = std::filesystem::temp_directory_path() /
                     ("em_scan_" + std::to_string(getpid()));
    ASSERT_TRUE(std::filesystem::create_directory(dir));
    std::ofstream file(dir / "board.json");
    file << R"({
        "Name": "Yosemite 4 Management Board",
        "Type": "Board",
        "Probe": "TRUE",
        "Exposes": []
    })";
    file.close();
    EXPECT_FALSE(file.fail());

    EntityManager em(bus, io, {dir}, {});
    std::filesystem::remove_all(dir);
    ASSERT_NO_FATAL_FAILURE(drainPendingBusCalls(*bus));
    ASSERT_EQ(em.configuration.configurations.size(), 1U);
    EXPECT_EQ(em.configuration.configurations.at(0).name,
              "Yosemite 4 Management Board");
}

TEST(PerformScan, ProcessesConfigurationWithTrueProbe)
{
    // Keep bus activity separate so the scan's event loop can drain.
    boost::asio::io_context busIo;
    auto bus = std::make_shared<sdbusplus::asio::connection>(
        busIo, sdbusplus::bus::new_default_user());

    boost::asio::io_context io;
    EntityManager em(bus, io, {}, {});
    SystemConfiguration missing;

    const json input = {
        {"Name", "Valid Board"},
        {"Type", "Board"},
        {"Probe", "TRUE"},
        {"Exposes", json::array({{{"Name", "Sensor"}, {"Type", "TMP75"}}})}};
    std::optional<EMConfig> optValid = EMConfig::fromJson(input);
    if (!optValid.has_value())
    {
        throw std::invalid_argument("did not parse");
    }
    const EMConfig& valid = optValid.value();

    std::vector<EMConfig> configurations = {valid};

    size_t completions = 0;
    auto scan = std::make_shared<scan::PerformScan>(
        em, missing, configurations,
        std::bind_front(recordScanCompletion, std::ref(completions)));

    scan->run();

    EXPECT_TRUE(std::ranges::contains(scan->passedProbes, valid.name));
    ASSERT_EQ(em.systemConfiguration.size(), 1U);
    EXPECT_EQ(em.systemConfiguration.at(valid.name).toJson(), valid.toJson());
    EXPECT_EQ(completions, 0);

    scan.reset();
    io.run();

    EXPECT_EQ(completions, 1);
    ASSERT_EQ(em.systemConfiguration.size(), 1U);
    EXPECT_EQ(em.systemConfiguration.at(valid.name).toJson(), valid.toJson());

    // Complete the initial power-state query while its callback target is
    // alive. sd-bus reports an infinite timeout once no method calls are
    // pending.
    ASSERT_NO_FATAL_FAILURE(drainPendingBusCalls(*bus));
}

TEST(RestorePersistedConfigurations, RegistersResolvedNameAndPreservesIndex)
{
    const std::string probeName = "Nvidia RTX PRO 6000 Blackwell $index";
    DBusInterface properties = {{"BUS", uint64_t{10}},
                                {"ADDRESS", uint64_t{80}}};
    const std::string recordId =
        scan::detail::getRecordName(properties, probeName);
    SystemConfiguration configuration = {
        {recordId, namedConfig("Nvidia RTX PRO 6000 Blackwell 2")}};
    const json original = configuration.at(recordId).toJson();
    SystemConfiguration cached;
    SystemConfiguration missing = configuration;
    scan::FoundDevices devices = {{properties, "/fru/blackwell"}};
    std::vector<std::string> passed;
    std::set<json> usedNames;
    std::list<size_t> indexes = {1, 2};

    scan::detail::restorePersistedConfigurations(
        devices, probeName, configuration, cached, missing, passed, usedNames,
        indexes);

    EXPECT_EQ(configuration.at(recordId).toJson(), original);
    EXPECT_EQ(passed,
              (std::vector<std::string>{"Nvidia RTX PRO 6000 Blackwell 2"}));
    EXPECT_TRUE(missing.empty());
    EXPECT_TRUE(devices.empty());
    EXPECT_EQ(usedNames, (std::set<json>{"Nvidia RTX PRO 6000 Blackwell 2"}));
    EXPECT_EQ(indexes, (std::list<size_t>{1}));
}

TEST(RestorePersistedConfigurations, MissingDeviceDoesNotRegisterHistoricalName)
{
    const std::string probeName = "Nvidia RTX PRO 6000 Blackwell $index";
    DBusInterface properties = {{"BUS", uint64_t{10}}};
    const std::string recordId =
        scan::detail::getRecordName(properties, probeName);
    SystemConfiguration configuration = {
        {recordId, namedConfig("Nvidia RTX PRO 6000 Blackwell 1")}};
    SystemConfiguration cached = configuration;
    SystemConfiguration missing = configuration;
    const json original = missing.at(recordId).toJson();
    scan::FoundDevices devices;
    std::vector<std::string> passed;
    std::set<json> usedNames;
    std::list<size_t> indexes = {1};

    scan::detail::restorePersistedConfigurations(
        devices, probeName, configuration, cached, missing, passed, usedNames,
        indexes);

    ASSERT_EQ(missing.size(), 1U);
    EXPECT_EQ(missing.at(recordId).toJson(), original);
    EXPECT_TRUE(passed.empty());
    EXPECT_TRUE(usedNames.empty());
    EXPECT_EQ(indexes, (std::list<size_t>{1}));
}

TEST(RestorePersistedConfigurations, KeepsUnmatchedInstanceMissing)
{
    const std::string probeName = "Nvidia RTX PRO 6000 Blackwell $index";
    DBusInterface first = {{"ADDRESS", uint64_t{80}}};
    DBusInterface second = {{"ADDRESS", uint64_t{81}}};
    const std::string firstId = scan::detail::getRecordName(first, probeName);
    const std::string secondId = scan::detail::getRecordName(second, probeName);
    SystemConfiguration configuration = {
        {firstId, namedConfig("Nvidia RTX PRO 6000 Blackwell 1")},
        {secondId, namedConfig("Nvidia RTX PRO 6000 Blackwell 2")}};
    SystemConfiguration cached;
    SystemConfiguration missing = configuration;
    scan::FoundDevices devices = {{second, "/fru/blackwell_1"}};
    std::vector<std::string> passed;
    std::set<json> usedNames;
    std::list<size_t> indexes = {1, 2};

    scan::detail::restorePersistedConfigurations(
        devices, probeName, configuration, cached, missing, passed, usedNames,
        indexes);

    ASSERT_EQ(missing.size(), 1U);
    EXPECT_EQ(missing.at(firstId).name, "Nvidia RTX PRO 6000 Blackwell 1");
    EXPECT_EQ(passed,
              (std::vector<std::string>{"Nvidia RTX PRO 6000 Blackwell 2"}));
    EXPECT_EQ(configuration.at(secondId).name,
              "Nvidia RTX PRO 6000 Blackwell 2");
}

TEST(RestorePersistedConfigurations, RestoresCachedMatchedInstance)
{
    const std::string probeName = "Nvidia RTX PRO 6000 Blackwell $index";
    DBusInterface properties = {{"BUS", uint64_t{10}}};
    const std::string recordId =
        scan::detail::getRecordName(properties, probeName);
    SystemConfiguration configuration;
    EMConfig restored = namedConfig("Nvidia RTX PRO 6000 Blackwell 2");
    restored.exposesRecords = toRecords(
        {{{"Name", "Disabled sensor"},
          {"Type", "TMP75"},
          {"Status", "disabled"}},
         {{"Name", "Runtime sensor"}, {"Type", "TMP75"}, {"Bus", 9}}});
    SystemConfiguration cached = {{recordId, restored}};
    SystemConfiguration missing;
    scan::FoundDevices devices = {{properties, "/fru/blackwell"}};
    std::vector<std::string> passed;
    std::set<json> usedNames;
    std::list<size_t> indexes = {1, 2};

    scan::detail::restorePersistedConfigurations(
        devices, probeName, configuration, cached, missing, passed, usedNames,
        indexes);

    EXPECT_EQ(configuration.at(recordId).name,
              "Nvidia RTX PRO 6000 Blackwell 2");
    EXPECT_EQ(configuration.at(recordId).toJson(), restored.toJson());
    EXPECT_EQ(passed,
              (std::vector<std::string>{"Nvidia RTX PRO 6000 Blackwell 2"}));
    EXPECT_TRUE(devices.empty());
    EXPECT_EQ(indexes, (std::list<size_t>{1}));
}

TEST(RestorePersistedConfigurations, RestoresLegacyCacheRuntimeChanges)
{
    const std::string probeName = "Board $index";
    DBusInterface properties = {{"BUS", uint64_t{10}}};
    const std::string recordId =
        scan::detail::getRecordName(properties, probeName);
    json board = {
        {"Name", "Board 2"},
        {"Type", "Board"},
        {"Probe", "TRUE"},
        {"Exposes",
         json::array(
             {nullptr,
              {{"Name", "Runtime sensor"}, {"Type", "TMP75"}, {"Bus", 9}}})}};
    board["xyz.openbmc_project.Inventory.Decorator.Asset"] = {
        {"Model", "runtime model"}};
    auto cached = systemConfigurationFromJson({{recordId, board}});
    if (!cached.has_value())
    {
        throw std::invalid_argument("could not parse config");
    }
    ASSERT_TRUE(cached->contains(recordId));
    SystemConfiguration configuration;
    SystemConfiguration missing;
    scan::FoundDevices devices = {{properties, "/fru/board"}};
    std::vector<std::string> passed;
    std::set<json> usedNames;
    std::list<size_t> indexes = {1, 2};

    scan::detail::restorePersistedConfigurations(
        devices, probeName, configuration, *cached, missing, passed, usedNames,
        indexes);

    board["Exposes"].erase(board["Exposes"].begin());
    EXPECT_EQ(configuration.at(recordId).toJson(), board);
    EXPECT_EQ(passed, (std::vector<std::string>{"Board 2"}));
    EXPECT_TRUE(devices.empty());
    EXPECT_EQ(indexes, (std::list<size_t>{1}));
}

// A templated Name is resolved against the device index, and the resolved name
// is registered so that another config's FOUND() on it can match.
TEST(UpdateSystemConfigurationForDevice, RegistersResolvedName)
{
    const std::string probeName = "Nvidia RTX PRO 6000 Blackwell $index";
    EMConfig record;
    record.name = probeName;
    record.type = "Board";
    DBusInterface properties = {{"BUS", uint64_t{10}}};
    const scan::DBusDeviceDescriptor device = {properties, "/fru/blackwell"};
    const MapperGetSubTreeResponse dbusProbeObjects;
    SystemConfiguration configuration;
    Topology topology;
    SystemConfiguration missing;
    std::vector<std::string> passed;
    std::set<json> usedNames;
    std::list<size_t> indexes = {1};
    std::optional<std::string> replaceStr;

    scan::detail::updateSystemConfigurationForDevice(
        record, probeName, device, dbusProbeObjects, configuration, topology,
        missing, passed, usedNames, indexes, replaceStr);

    EXPECT_EQ(passed,
              (std::vector<std::string>{"Nvidia RTX PRO 6000 Blackwell 1"}));
    const std::string recordId =
        scan::detail::getRecordName(properties, probeName);
    EXPECT_EQ(configuration.at(recordId).name,
              "Nvidia RTX PRO 6000 Blackwell 1");
    EXPECT_TRUE(indexes.empty());
}

// Each found device takes the next index, so every instance registers its own
// resolved name.
TEST(UpdateSystemConfigurationForDevice, RegistersEachInstance)
{
    const std::string probeName = "Nvidia RTX PRO 6000 Blackwell $index";
    EMConfig record;
    record.name = probeName;
    record.type = "Board";
    DBusInterface first = {{"BUS", uint64_t{10}}};
    DBusInterface second = {{"BUS", uint64_t{11}}};
    const MapperGetSubTreeResponse dbusProbeObjects;
    SystemConfiguration configuration;
    Topology topology;
    SystemConfiguration missing;
    std::vector<std::string> passed;
    std::set<json> usedNames;
    std::list<size_t> indexes = {1, 2};
    std::optional<std::string> replaceStr;

    for (const scan::DBusDeviceDescriptor& device :
         {scan::DBusDeviceDescriptor{first, "/fru/blackwell_0"},
          scan::DBusDeviceDescriptor{second, "/fru/blackwell_1"}})
    {
        scan::detail::updateSystemConfigurationForDevice(
            record, probeName, device, dbusProbeObjects, configuration,
            topology, missing, passed, usedNames, indexes, replaceStr);
    }

    EXPECT_EQ(passed,
              (std::vector<std::string>{"Nvidia RTX PRO 6000 Blackwell 1",
                                        "Nvidia RTX PRO 6000 Blackwell 2"}));
}

TEST(TemplateFields, ResolvesExtraObjects)
{
    const DBusObject dbusObject = {
        {"xyz.openbmc_project.FruDevice",
         {{"CHASSIS_INFO_AM1", std::string("020011223301")},
          {"CHASSIS_INFO_AM2", std::string("020011223302")}}}};

    const json input = {
        {"Name", "Test Board"},
        {"Type", "Board"},
        {"Probe", "TRUE"},
        {"Exposes", json::array()},
        {"Extra",
         json::array({{{"Name", "NIC $index"},
                       {"Interfaces",
                        {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                          {{"MACAddress", "$CHASSIS_INFO_AM1"}}}}}},
                      {{"Name", "NIC1"},
                       {"Interfaces",
                        {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                          {{"MACAddress", "$CHASSIS_INFO_AM2"}}}}}}})}};

    auto record = EMConfig::fromJson(input);
    if (!record.has_value())
    {
        throw std::invalid_argument("could not parse config");
    }

    SystemConfiguration configuration;
    std::optional<std::string> replaceStr;
    scan::detail::applyTemplatesAndExposeActions(
        record->name, *record, dbusObject, 0, replaceStr, configuration);

    const json resolved = record->toJson();
    ASSERT_TRUE(resolved.contains("Extra"));
    ASSERT_EQ(resolved.at("Extra").size(), 2U);

    const auto& nic0 = resolved.at("Extra").at(0);
    EXPECT_EQ(nic0.at("Name"), "NIC 0");
    EXPECT_EQ(nic0.at("Interfaces")
                  .at("xyz.openbmc_project.Inventory.Item.NetworkInterface")
                  .at("MACAddress"),
              "020011223301");

    const auto& nic1 = resolved.at("Extra").at(1);
    EXPECT_EQ(nic1.at("Name"), "NIC1");
    EXPECT_EQ(nic1.at("Interfaces")
                  .at("xyz.openbmc_project.Inventory.Item.NetworkInterface")
                  .at("MACAddress"),
              "020011223302");
}

using ManagedObjects = std::map<
    sdbusplus::object_path,
    std::map<std::string,
             std::map<std::string,
                      std::variant<std::string, uint8_t, uint64_t, int64_t,
                                   double, bool, std::vector<std::string>>>>>;

static ManagedObjects getManagedInventoryObjects(
    boost::asio::io_context& busIo, sdbusplus::asio::connection& bus)
{
    ManagedObjects objects;
    boost::system::error_code ecOut;
    bool done = false;
    bus.async_method_call(
        [&](const boost::system::error_code& ec, ManagedObjects res) {
            ecOut = ec;
            if (!ec)
            {
                objects = std::move(res);
            }
            done = true;
        },
        bus.get_unique_name(), "/xyz/openbmc_project/inventory",
        "org.freedesktop.DBus.ObjectManager", "GetManagedObjects");
    for (int i = 0; !done && i < 100; ++i)
    {
        busIo.run_one_for(std::chrono::milliseconds(50));
    }
    EXPECT_TRUE(done);
    EXPECT_FALSE(ecOut) << ecOut.message();
    return objects;
}

TEST(PostToDbus, PublishesAndRemovesExtraObjects)
{
    boost::asio::io_context busIo;
    auto bus = std::make_shared<sdbusplus::asio::connection>(
        busIo, sdbusplus::bus::new_default_user());

    boost::asio::io_context io;
    EntityManager em(bus, io, {}, {});

    const json board = {
        {"Name", "Test Board"},
        {"Type", "Board"},
        {"Probe", "TRUE"},
        {"Exposes", json::array({{{"Name", "Bmc0"}, {"Type", "Bmc"}}})},
        {"Extra",
         json::array(
             {{{"Name", "NIC 0"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "02:00:11:22:33:01"}}}}}},
              {{"Name", "NIC1"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "02:00:11:22:33:02"}}},
                 {"xyz.openbmc_project.Inventory.Decorator.LocationCode",
                  {{"LocationCode", "NIC_SLOT_1"}}}}}},
              {{"Name", "NIC_0"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "02:00:11:22:33:99"}}},
                 {"xyz.openbmc_project.Inventory.Decorator.LocationCode",
                  {{"LocationCode", "SLOT_0"}}}}}},
              {{"Name", "Bmc0"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "02:00:11:22:33:03"}}}}}}})}};

    auto config = EMConfig::fromJson(board);
    if (!config.has_value())
    {
        throw std::invalid_argument("could not parse config");
    }

    // Simulate an Extra record whose templated Name resolved to empty.
    ExtraObject emptyName;
    emptyName.name = "";
    emptyName
        .interfaces["xyz.openbmc_project.Inventory.Item.NetworkInterface"] = {
        {"MACAddress", "02:00:11:22:33:04"}};
    config->extraObjects.push_back(std::move(emptyName));

    em.systemConfiguration["Test Board"] = *config;
    em.postToDbus(em.systemConfiguration);

    const sdbusplus::object_path boardPath(
        "/xyz/openbmc_project/inventory/system/board/Test_Board");
    const sdbusplus::object_path nic0Path(
        "/xyz/openbmc_project/inventory/system/board/Test_Board/NIC_0");
    const sdbusplus::object_path nic1Path(
        "/xyz/openbmc_project/inventory/system/board/Test_Board/NIC1");
    const sdbusplus::object_path bmc0Path(
        "/xyz/openbmc_project/inventory/system/board/Test_Board/Bmc0");
    const std::string netIntf =
        "xyz.openbmc_project.Inventory.Item.NetworkInterface";
    const std::string locIntf =
        "xyz.openbmc_project.Inventory.Decorator.LocationCode";
    const std::string cfgObjIntf = "xyz.openbmc_project.Configuration.Object";

    const ManagedObjects objects = getManagedInventoryObjects(busIo, *bus);

    // Empty resolved Name is skipped instead of publishing on the board path.
    ASSERT_TRUE(objects.contains(boardPath));
    EXPECT_FALSE(objects.at(boardPath).contains(netIntf));

    // "NIC 0" takes /NIC_0 without Configuration.Object; sanitized collision
    // "NIC_0" is skipped entirely (its LocationCode is not merged in).
    ASSERT_TRUE(objects.contains(nic0Path));
    ASSERT_TRUE(objects.at(nic0Path).contains(netIntf));
    EXPECT_EQ(std::get<std::string>(
                  objects.at(nic0Path).at(netIntf).at("MACAddress")),
              "02:00:11:22:33:01");
    EXPECT_FALSE(objects.at(nic0Path).contains(locIntf));
    EXPECT_FALSE(objects.at(nic0Path).contains(cfgObjIntf));

    // Second Extra child carries a second NetworkInterface and multiple
    // interfaces on its own path.
    ASSERT_TRUE(objects.contains(nic1Path));
    ASSERT_TRUE(objects.at(nic1Path).contains(netIntf));
    EXPECT_EQ(std::get<std::string>(
                  objects.at(nic1Path).at(netIntf).at("MACAddress")),
              "02:00:11:22:33:02");
    ASSERT_TRUE(objects.at(nic1Path).contains(locIntf));
    EXPECT_EQ(std::get<std::string>(
                  objects.at(nic1Path).at(locIntf).at("LocationCode")),
              "NIC_SLOT_1");

    // Extra keeps its path; colliding Exposes record is skipped.
    ASSERT_TRUE(objects.contains(bmc0Path));
    EXPECT_TRUE(objects.at(bmc0Path).contains(netIntf));
    EXPECT_FALSE(
        objects.at(bmc0Path).contains("xyz.openbmc_project.Configuration.Bmc"));
    EXPECT_FALSE(objects.at(bmc0Path).contains(cfgObjIntf));

    em.dbus_interface.removeDeviceInterfaces(*config);

    const ManagedObjects objectsAfter = getManagedInventoryObjects(busIo, *bus);
    EXPECT_FALSE(objectsAfter.contains(nic0Path));
    EXPECT_FALSE(objectsAfter.contains(nic1Path));
    EXPECT_FALSE(objectsAfter.contains(bmc0Path));

    ASSERT_NO_FATAL_FAILURE(drainPendingBusCalls(*bus));
}
