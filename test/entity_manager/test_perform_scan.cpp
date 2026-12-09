#include "entity_manager/perform_scan.hpp"
#include "entity_manager/probe_parser.hpp"
#include "entity_manager/topology.hpp"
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
    record.exposesRecords = {
        {{"Name", "Fan $index"},
         {"Type", "AspeedFan"},
         {"BindConnector", "Connector $index"}},
        {{"Name", "Connector $index"},
         {"Type", "IntelFanConnector"},
         {"Status", "disabled"},
         {"Pwm", 0},
         {"Tachs", json::array({0})},
         {"PwmName", "PWM $index"}}};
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
    record.exposesRecords.at(0)["BindConnector"] = "Connector";
    record.exposesRecords.at(1)["Name"] = "Connector";
    record.exposesRecords.at(1)["PwmName"] = "PWM $index $unresolved";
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
        record.exposesRecords = {
            {{"Name", "Sensor $index"}, {"Type", "TMP75"}, {"Bus", "$bus"}}};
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
    cached.exposesRecords = {{}, connector.get<json::object_t>()};
    EMConfig record;
    record.name = "Fan board";
    record.exposesRecords = {{{"Name", "Fan"},
                              {"Type", "AspeedFan"},
                              {"BindConnector", "Connector"}}};
    const DBusObject dbusObject = {{"", {}}};
    std::optional<std::string> replaceStr;

    scan::detail::applyTemplatesAndExposeActions("fan", record, dbusObject, 1,
                                                 replaceStr, configuration);

    EXPECT_TRUE(configuration.at("cached").exposesRecords.at(0).empty());
    EXPECT_EQ(record.exposesRecords.at(0).at("Connector").at("Name"),
              "Connector");
    EXPECT_EQ(configuration.at("cached").exposesRecords.at(1).at("Status"),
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
    restored.exposesRecords = {
        {{"Name", "Disabled sensor"},
         {"Type", "TMP75"},
         {"Status", "disabled"}},
        {{"Name", "Runtime sensor"}, {"Type", "TMP75"}, {"Bus", 9}}};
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
          {"CHASSIS_INFO_AM2", std::string("aa:bb:cc:dd:ee:ff")}}}};

    const json input = {
        {"Name", "Ventura2 RMC"},
        {"Type", "Board"},
        {"Probe", "TRUE"},
        {"Exposes", json::array()},
        {"Extra",
         json::array(
             {{{"Name", "NIC $index"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "$CHASSIS_INFO_AM1"}}}}}},
              {{"Name", "NIC1"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "$CHASSIS_INFO_AM2"}}},
                 {"xyz.openbmc_project.Inventory.Decorator.LocationCode",
                  {{"LocationCode", "Port $MISSING"}}}}}}})}};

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
    const auto& nic0Mac = nic0.at("Interfaces")
                              .at("xyz.openbmc_project.Inventory.Item."
                                  "NetworkInterface")
                              .at("MACAddress");
    EXPECT_TRUE(nic0Mac.is_string());
    EXPECT_EQ(nic0Mac, "020011223301");

    const auto& nic1 = resolved.at("Extra").at(1);
    EXPECT_EQ(nic1.at("Name"), "NIC1");
    EXPECT_EQ(nic1.at("Interfaces")
                  .at("xyz.openbmc_project.Inventory.Item.NetworkInterface")
                  .at("MACAddress"),
              "aa:bb:cc:dd:ee:ff");
    EXPECT_EQ(nic1.at("Interfaces")
                  .at("xyz.openbmc_project.Inventory.Decorator.LocationCode")
                  .at("LocationCode"),
              "Port ");
}

TEST(TemplateFields, DropsExtraObjectWithEmptyResolvedName)
{
    const DBusObject dbusObject = {{"xyz.openbmc_project.FruDevice", {}}};

    const json input = {
        {"Name", "Ventura2 RMC"},
        {"Type", "Board"},
        {"Probe", "TRUE"},
        {"Exposes", json::array()},
        {"Extra",
         json::array(
             {{{"Name", "$MISSING_NAME"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.Bmc", json::object()}}}},
              {{"Name", "NIC1"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "02:00:11:22:33:02"}}}}}}})}};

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
    ASSERT_EQ(resolved.at("Extra").size(), 1U);
    EXPECT_EQ(resolved.at("Extra").at(0).at("Name"), "NIC1");

    // Resolved configuration must still round-trip through EMConfig::fromJson
    // so cached last.json reloads cleanly on next boot.
    EXPECT_TRUE(EMConfig::fromJson(resolved).has_value());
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

TEST(PostToDbus, PublishesMultipleExtraObjectsAndRemovesThem)
{
    boost::asio::io_context busIo;
    auto bus = std::make_shared<sdbusplus::asio::connection>(
        busIo, sdbusplus::bus::new_default_user());

    boost::asio::io_context io;
    EntityManager em(bus, io, {}, {});

    const json board = {
        {"Name", "Ventura2 RMC"},
        {"Type", "Board"},
        {"Probe", "TRUE"},
        {"Exposes", json::array()},
        {"Extra",
         json::array(
             {{{"Name", "NIC0"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "02:00:11:22:33:01"}}}}}},
              {{"Name", "NIC1"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "02:00:11:22:33:02"}}},
                 {"xyz.openbmc_project.Inventory.Decorator.LocationCode",
                  {{"LocationCode", "NIC_SLOT_1"}}},
                 {"xyz.openbmc_project.Inventory.Item.System",
                  json::object()}}}}})}};

    auto config = EMConfig::fromJson(board);
    if (!config.has_value())
    {
        throw std::invalid_argument("could not parse config");
    }
    em.systemConfiguration["Ventura2 RMC"] = *config;
    em.postToDbus(em.systemConfiguration);

    const sdbusplus::object_path nic0Path(
        "/xyz/openbmc_project/inventory/system/board/Ventura2_RMC/NIC0");
    const sdbusplus::object_path nic1Path(
        "/xyz/openbmc_project/inventory/system/board/Ventura2_RMC/NIC1");
    const std::string netIntf =
        "xyz.openbmc_project.Inventory.Item.NetworkInterface";
    const std::string locIntf =
        "xyz.openbmc_project.Inventory.Decorator.LocationCode";
    const std::string sysIntf = "xyz.openbmc_project.Inventory.Item.System";
    const std::string cfgObjIntf = "xyz.openbmc_project.Configuration.Object";

    const ManagedObjects objects = getManagedInventoryObjects(busIo, *bus);
    ASSERT_TRUE(objects.contains(nic0Path));
    ASSERT_TRUE(objects.at(nic0Path).contains(netIntf));
    EXPECT_EQ(std::get<std::string>(
                  objects.at(nic0Path).at(netIntf).at("MACAddress")),
              "02:00:11:22:33:01");
    EXPECT_FALSE(objects.at(nic0Path).contains(cfgObjIntf));

    ASSERT_TRUE(objects.contains(nic1Path));
    ASSERT_TRUE(objects.at(nic1Path).contains(netIntf));
    EXPECT_EQ(std::get<std::string>(
                  objects.at(nic1Path).at(netIntf).at("MACAddress")),
              "02:00:11:22:33:02");
    ASSERT_TRUE(objects.at(nic1Path).contains(locIntf));
    EXPECT_EQ(std::get<std::string>(
                  objects.at(nic1Path).at(locIntf).at("LocationCode")),
              "NIC_SLOT_1");
    EXPECT_TRUE(objects.at(nic1Path).contains(sysIntf));
    EXPECT_FALSE(objects.at(nic1Path).contains(cfgObjIntf));

    em.dbus_interface.removeDeviceInterfaces(*config);

    const ManagedObjects objectsAfter = getManagedInventoryObjects(busIo, *bus);
    EXPECT_FALSE(objectsAfter.contains(nic0Path));
    EXPECT_FALSE(objectsAfter.contains(nic1Path));

    ASSERT_NO_FATAL_FAILURE(drainPendingBusCalls(*bus));
}

TEST(PostToDbus, ExtraHandlesSchemaTypesAndCollisions)
{
    const std::filesystem::path schemaDir =
        std::filesystem::temp_directory_path() /
        ("em_extra_schema_test_" + std::to_string(getpid()));
    std::filesystem::remove_all(schemaDir);
    std::filesystem::create_directories(schemaDir);
    std::ofstream(schemaDir / "openbmc-dbus.json") << R"({
        "$defs": {
            "ExtraInterfaces": {
                "properties": {
                    "xyz.openbmc_project.Inventory.Item.Drive": {
                        "$ref": "#/$defs/xyz/Drive"
                    }
                }
            },
            "xyz": {
                "Drive": {
                    "properties": {
                        "Life": {"type": "number", "x-dbus-type": "byte"}
                    }
                }
            }
        }
    })";

    boost::asio::io_context busIo;
    auto bus = std::make_shared<sdbusplus::asio::connection>(
        busIo, sdbusplus::bus::new_default_user());

    boost::asio::io_context io;
    EntityManager em(bus, io, {}, schemaDir);

    const json board = {
        {"Name", "Test Board"},
        {"Type", "Board"},
        {"Probe", "TRUE"},
        {"Exposes", json::array()},
        {"Extra",
         json::array(
             {{{"Name", "Drive0"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.Drive",
                  {{"Life", 42}}}}}},
              {{"Name", "DriveBad"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.Drive", {{"Life", 300}}},
                 {"xyz.openbmc_project.Inventory.Decorator.LocationCode",
                  {{"LocationCode", "BAY_1"}}}}}},
              {{"Name", "NIC 0"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "02:00:11:22:33:01"}}}}}},
              {{"Name", "NIC_0"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "02:00:11:22:33:99"}}},
                 {"xyz.openbmc_project.Inventory.Decorator.LocationCode",
                  {{"LocationCode", "SLOT_0"}}}}}}})}};

    auto config = EMConfig::fromJson(board);
    if (!config.has_value())
    {
        throw std::invalid_argument("could not parse config");
    }
    em.systemConfiguration["Test Board"] = *config;
    em.postToDbus(em.systemConfiguration);

    const sdbusplus::object_path drive0Path(
        "/xyz/openbmc_project/inventory/system/board/Test_Board/Drive0");
    const sdbusplus::object_path driveBadPath(
        "/xyz/openbmc_project/inventory/system/board/Test_Board/DriveBad");
    const sdbusplus::object_path nic0Path(
        "/xyz/openbmc_project/inventory/system/board/Test_Board/NIC_0");
    const std::string driveIntf = "xyz.openbmc_project.Inventory.Item.Drive";
    const std::string netIntf =
        "xyz.openbmc_project.Inventory.Item.NetworkInterface";
    const std::string locIntf =
        "xyz.openbmc_project.Inventory.Decorator.LocationCode";

    const ManagedObjects objects = getManagedInventoryObjects(busIo, *bus);

    // Valid x-dbus-type byte property publishes as uint8_t.
    ASSERT_TRUE(objects.contains(drive0Path));
    ASSERT_TRUE(objects.at(drive0Path).contains(driveIntf));
    EXPECT_EQ(
        std::get<uint8_t>(objects.at(drive0Path).at(driveIntf).at("Life")),
        uint8_t{42});

    // Unconvertible property (300 > 255) leaves out Drive but keeps sibling
    // LocationCode interface.
    ASSERT_TRUE(objects.contains(driveBadPath));
    EXPECT_FALSE(objects.at(driveBadPath).contains(driveIntf));
    ASSERT_TRUE(objects.at(driveBadPath).contains(locIntf));
    EXPECT_EQ(std::get<std::string>(
                  objects.at(driveBadPath).at(locIntf).at("LocationCode")),
              "BAY_1");

    // Sanitized name collision ("NIC 0" vs "NIC_0"): the first record takes
    // the path and the colliding second record is skipped entirely.
    ASSERT_TRUE(objects.contains(nic0Path));
    ASSERT_TRUE(objects.at(nic0Path).contains(netIntf));
    EXPECT_EQ(std::get<std::string>(
                  objects.at(nic0Path).at(netIntf).at("MACAddress")),
              "02:00:11:22:33:01");
    EXPECT_FALSE(objects.at(nic0Path).contains(locIntf));

    em.dbus_interface.removeDeviceInterfaces(*config);
    ASSERT_NO_FATAL_FAILURE(drainPendingBusCalls(*bus));
    std::filesystem::remove_all(schemaDir);
}

TEST(PostToDbus, ExtraSkipsInterfaceWithEmptyResolvedValue)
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
        {"Exposes", json::array()},
        {"Extra",
         json::array(
             {{{"Name", "NIC0"},
               {"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", ""}}},
                 {"xyz.openbmc_project.Inventory.Decorator.LocationCode",
                  {{"LocationCode", "SLOT_0"}}}}}}})}};

    auto config = EMConfig::fromJson(board);
    if (!config.has_value())
    {
        throw std::invalid_argument("could not parse config");
    }
    em.systemConfiguration["Test Board"] = *config;
    em.postToDbus(em.systemConfiguration);

    const sdbusplus::object_path nic0Path(
        "/xyz/openbmc_project/inventory/system/board/Test_Board/NIC0");
    const std::string netIntf =
        "xyz.openbmc_project.Inventory.Item.NetworkInterface";
    const std::string locIntf =
        "xyz.openbmc_project.Inventory.Decorator.LocationCode";

    const ManagedObjects objects = getManagedInventoryObjects(busIo, *bus);

    // The interface whose property resolved to an empty string is left out, so
    // consumers never see a MAC address they cannot parse. Its sibling on the
    // same child object is still published.
    ASSERT_TRUE(objects.contains(nic0Path));
    EXPECT_FALSE(objects.at(nic0Path).contains(netIntf));
    ASSERT_TRUE(objects.at(nic0Path).contains(locIntf));

    em.dbus_interface.removeDeviceInterfaces(*config);
    ASSERT_NO_FATAL_FAILURE(drainPendingBusCalls(*bus));
}

TEST(PostToDbus, ExtraDoesNotTakeAnExposesRecordPath)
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
        {"Exposes", json::array({{{"Name", "NIC0"}, {"Type", "Bmc"}}})},
        {"Extra",
         json::array({{{"Name", "NIC0"},
                       {"Interfaces",
                        {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                          {{"MACAddress", "02:00:11:22:33:01"}}}}}}})}};

    auto config = EMConfig::fromJson(board);
    if (!config.has_value())
    {
        throw std::invalid_argument("could not parse config");
    }
    em.systemConfiguration["Test Board"] = *config;
    em.postToDbus(em.systemConfiguration);

    const sdbusplus::object_path nic0Path(
        "/xyz/openbmc_project/inventory/system/board/Test_Board/NIC0");
    const std::string bmcIntf = "xyz.openbmc_project.Configuration.Bmc";
    const std::string netIntf =
        "xyz.openbmc_project.Inventory.Item.NetworkInterface";

    const ManagedObjects objects = getManagedInventoryObjects(busIo, *bus);

    // The Exposes record keeps the object path; the Extra record with the same
    // Name is skipped instead of merging into it.
    ASSERT_TRUE(objects.contains(nic0Path));
    EXPECT_TRUE(objects.at(nic0Path).contains(bmcIntf));
    EXPECT_FALSE(objects.at(nic0Path).contains(netIntf));

    em.dbus_interface.removeDeviceInterfaces(*config);
    ASSERT_NO_FATAL_FAILURE(drainPendingBusCalls(*bus));
}
