// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation

#include "entity_manager.hpp"

#include "../dbus_util.hpp"
#include "../utils.hpp"
#include "../variant_visitors.hpp"
#include "config_pointer.hpp"
#include "configuration.hpp"
#include "dbus_interface.hpp"
#include "log_device_inventory.hpp"
#include "overlay.hpp"
#include "perform_scan.hpp"
#include "record_probe.hpp"
#include "topology.hpp"
#include "utils.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/container/flat_set.hpp>
#include <boost/range/iterator_range.hpp>
#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>
#include <xyz/openbmc_project/Association/Definitions/common.hpp>
#include <xyz/openbmc_project/Configuration/Object/common.hpp>
#include <xyz/openbmc_project/Inventory/Item/Bmc/common.hpp>
#include <xyz/openbmc_project/Inventory/Item/System/common.hpp>
#include <xyz/openbmc_project/Inventory/Item/common.hpp>

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <flat_map>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
constexpr const char* tempConfigDir = "/tmp/configuration/";
constexpr const char* lastConfiguration = "/tmp/configuration/last.json";

static constexpr std::array<const char*, 6> settableInterfaces = {
    "FanProfile", "Pid", "Pid.Zone", "Stepwise", "Thresholds", "Polling"};

sdbusplus::asio::PropertyPermission getPermission(const std::string& interface)
{
    return std::find(settableInterfaces.begin(), settableInterfaces.end(),
                     interface) != settableInterfaces.end()
               ? sdbusplus::asio::PropertyPermission::readWrite
               : sdbusplus::asio::PropertyPermission::readOnly;
}

EntityManager::EntityManager(
    std::shared_ptr<sdbusplus::asio::connection>& systemBus,
    boost::asio::io_context& io,
    const std::vector<std::filesystem::path>& configurationDirectories,
    const std::filesystem::path& schemaDirectory,
    std::filesystem::path configCacheDir) :
    systemBus(systemBus),
    objServer(sdbusplus::asio::object_server(systemBus, /*skipManager=*/true)),
    configuration(configurationDirectories, schemaDirectory), lastConfig(),
    systemConfiguration(), io(io), configCache(std::move(configCacheDir)),
    dbus_interface(io, objServer, schemaDirectory, configCache),
    powerStatus(*systemBus), propertiesChangedTimer(io)
{
    // All other objects that EntityManager currently support are under the
    // inventory subtree.
    // See the discussion at
    // https://discord.com/channels/775381525260664832/1018929092009144380
    objServer.add_manager("/xyz/openbmc_project/inventory");

    auto entityIface = objServer.add_interface(emDbusPath, emDbusName);
    entityIface->register_method("ReScan", [this]() {
        propertiesChangedCallback();
    });
    dbus_interface::tryIfaceInitialize(entityIface);

    initFilters(configuration.probeInterfaces);
}

void EntityManager::postToDbus(const SystemConfiguration& newConfiguration)
{
    std::map<sdbusplus::object_path, std::string> newObjects; // path -> name

    // iterate through configurations
    for (const auto& [configId, configObject] : newConfiguration)
    {
        postBoardToDBus(configId, configObject, newObjects);
    }

    for (const auto& [assocPath, assocPropValue] :
         topology.getAssocs(std::views::keys(newObjects)))
    {
        auto findBoard = newObjects.find(assocPath);
        if (findBoard == newObjects.end())
        {
            continue;
        }

        auto ifacePtr = dbus_interface.createInterface(
            assocPath,
            sdbusplus::common::xyz::openbmc_project::association::Definitions::
                interface,
            findBoard->second);

        ifacePtr->register_property("Associations", assocPropValue);
        dbus_interface::tryIfaceInitialize(ifacePtr);
    }
}

void EntityManager::postProbeConfig(
    const sdbusplus::object_path& objectPath, const std::string& configName,
    const std::string& configType, const std::vector<std::string>& probeStmt,
    const std::string& parent)
{
    std::shared_ptr<sdbusplus::asio::dbus_interface> iface =
        dbus_interface.createInterface(
            objectPath, "xyz.openbmc_project.Configuration.Probe", parent);

    iface->register_property("Name", configName);
    iface->register_property("Type", configType);
    iface->register_property("Probe", probeStmt);

    dbus_interface::tryIfaceInitialize(iface);
}

void EntityManager::postBoardToDBus(
    const std::string& configId, const EMConfig& configObject,
    std::map<sdbusplus::object_path, std::string>& newObjects)
{
    std::string configName = configObject.name;
    std::string configNameOrig = configObject.name;
    // loop through newConfiguration, but use values from system
    // configuration to be able to modify via dbus later
    EMConfig configValues = systemConfiguration[configId];
    std::optional<std::string> resolvedType =
        em_utils::resolveConfigType(configValues.type);
    if (!resolvedType)
    {
        lg2::error(
            "Type for {CONFIG} was missing, not a string, or not a valid "
            "D-Bus path segment, dropping",
            "CONFIG", configName);
        return;
    }
    const std::string& configType = *resolvedType;

    lg2::debug("post {TYPE} '{NAME}' to DBus", "TYPE", configType, "NAME",
               configName);

    const sdbusplus::object_path objectPath =
        em_utils::buildInventorySystemPath(configName, configType);

    std::shared_ptr<sdbusplus::asio::dbus_interface> inventoryIface =
        dbus_interface.createInterface(
            objectPath,
            sdbusplus::common::xyz::openbmc_project::inventory::Item::interface,
            configNameOrig);

    dbus_interface.createAddObjectMethod(configId, objectPath,
                                         systemConfiguration, configNameOrig);

    // A configuration type only gets a top-level interface if it is listed
    // here. Adding a type to the schema is therefore not enough to make
    // entity-manager claim an interface for it, which keeps us from exporting
    // interfaces that aren't defined in phosphor-dbus-interfaces.
    static const std::flat_map<std::string, std::string> typeToInterface = {
        {"Board", "xyz.openbmc_project.Inventory.Item.Board"},
        {"Cable", "xyz.openbmc_project.Inventory.Item.Cable"},
        {"Chassis", "xyz.openbmc_project.Inventory.Item.Chassis"},
        {"Cpu", "xyz.openbmc_project.Inventory.Item.Cpu"},
        // NVMe has no phosphor-dbus-interfaces definition, but is exported
        // today and consumers rely on it.
        {"NVMe", "xyz.openbmc_project.Inventory.Item.NVMe"},
        {"PowerSupply", "xyz.openbmc_project.Inventory.Item.PowerSupply"},
        {"Valve", "xyz.openbmc_project.Inventory.Item.Valve"},
        // A platform is not an inventory item, so it is named under the
        // Configuration namespace instead.
        {"Platform", "xyz.openbmc_project.Configuration.Platform"},
    };

    std::shared_ptr<sdbusplus::asio::dbus_interface> typeIface;
    auto findInterface = typeToInterface.find(configType);
    const std::string invItemIntf = findInterface != typeToInterface.end()
                                        ? findInterface->second
                                        : std::string{};

    postProbeConfig(objectPath, configNameOrig, configType,
                    configValues.probeStmt, configNameOrig);

    // iterate through configuration properties
    for (const auto& [propName, propValue] : configValues.extraInterfaces)
    {
        std::shared_ptr<sdbusplus::asio::dbus_interface> iface =
            dbus_interface.createInterface(objectPath, propName,
                                           configNameOrig);
        if (propName == invItemIntf)
        {
            typeIface = iface;
        }

        dbus_interface.populateInterfaceFromJson(
            systemConfiguration, ConfigPointer(configId, propName), iface,
            propValue, propName);
    }

    // The type interface is what consumers find the configuration by, so it
    // is still published, without properties, if its own were left out.
    if (typeIface != nullptr && !typeIface->is_initialized())
    {
        lg2::error("Publishing {INTF} of {NAME} without its properties", "INTF",
                   invItemIntf, "NAME", configNameOrig);
        dbus_interface::tryIfaceInitialize(typeIface);
    }

    if (typeIface == nullptr && !invItemIntf.empty())
    {
        // Name, Type and Probe say how the configuration was matched and
        // are published on Configuration.Probe.
        typeIface = dbus_interface.createInterface(objectPath, invItemIntf,
                                                   configNameOrig);
        dbus_interface::tryIfaceInitialize(typeIface);
    }

    for (size_t exposesIndex = 0;
         exposesIndex < configValues.exposesRecords.size(); ++exposesIndex)
    {
        // Records with a Probe are published by refreshPlatformRecords.
        if (configValues.exposesRecords[exposesIndex].empty() ||
            exposesIndex < configValues.recordProbes.size())
        {
            continue;
        }
        std::optional<sdbusplus::object_path> itemPath =
            postExposesRecordsToDBus(configValues.exposesRecords[exposesIndex],
                                     exposesIndex, configNameOrig, configId,
                                     objectPath, configType);
        if (itemPath)
        {
            dbus_interface.addConfigObject(*itemPath, configNameOrig);
        }
    }

    newObjects.emplace(objectPath, configNameOrig);
}

// if status is not found it is assumed to be status = 'okay'
static bool recordDisabled(const nlohmann::json::object_t& item)
{
    auto findStatus = item.find("Status");
    return findStatus != item.end() && findStatus->second == "disabled";
}

std::optional<sdbusplus::object_path> EntityManager::findBoardEntry(
    const std::string& boardName, const std::string& entryName) const
{
    // Another configuration may share the board's Name.
    for (const auto& [_, config] : systemConfiguration)
    {
        if (config.name != boardName)
        {
            continue;
        }
        std::optional<std::string> type =
            em_utils::resolveConfigType(config.type);
        if (!type || *type == "Platform")
        {
            continue;
        }
        for (const nlohmann::json::object_t& entry : config.exposesRecords)
        {
            auto name = entry.find("Name");
            if (name == entry.end() || name->second != entryName ||
                recordDisabled(entry))
            {
                continue;
            }
            std::string boardSegment = boardName;
            return em_utils::buildInventorySystemPath(boardSegment, *type) /
                   dbus_util::sanitizeForDBusPathSegment(entryName);
        }
    }
    return std::nullopt;
}

void EntityManager::refreshDescribesAssoc(
    const EMConfig& config, size_t exposesIndex,
    const sdbusplus::object_path& ifacePath)
{
    static constexpr std::string_view assocIface = sdbusplus::common::xyz::
        openbmc_project::association::Definitions::interface;

    removeInterfaces(config, [&](auto& iface) {
        return iface.get_object_path() == ifacePath &&
               iface.get_interface_name() == assocIface;
    });

    const nlohmann::json::object_t& item = config.exposesRecords[exposesIndex];
    const std::string& recordName =
        item.at("Name").get_ref<const std::string&>();
    auto board = item.find("Board");
    if (board == item.end() || !board->second.is_string())
    {
        return;
    }
    std::optional<sdbusplus::object_path> entry =
        findBoardEntry(board->second.get_ref<const std::string&>(), recordName);
    if (!entry)
    {
        lg2::debug("No entry {NAME} on board {BOARD}", "NAME", recordName,
                   "BOARD", board->second);
        return;
    }

    std::shared_ptr<sdbusplus::asio::dbus_interface> iface =
        dbus_interface.createInterface(ifacePath, std::string(assocIface),
                                       config.name);
    iface->register_property(
        "Associations",
        std::vector<Association>{{"describes", "described_by", entry->str}});
    dbus_interface::tryIfaceInitialize(iface);
}

static sdbusplus::object_path recordPath(
    const sdbusplus::object_path& objectPath, const std::string& recordName)
{
    return objectPath / dbus_util::sanitizeForDBusPathSegment(recordName);
}

std::optional<sdbusplus::object_path> EntityManager::postExposesRecordsToDBus(
    const nlohmann::json::object_t& item, size_t exposesIndex,
    const std::string& configNameOrig, const std::string& boardId,
    const sdbusplus::object_path& objectPath, const std::string& configType)
{
    const ConfigPointer configPointerPath(boardId, exposesIndex);

    auto findName = item.find("Name");
    if (findName == item.end())
    {
        lg2::error("cannot find name in field {ITEM}", "ITEM",
                   nlohmann::json(item));
        return std::nullopt;
    }
    if (recordDisabled(item))
    {
        return std::nullopt;
    }
    auto findType = item.find("Type");
    std::string itemType = "unknown";
    if (findType != item.end())
    {
        itemType = findType->second.get<std::string>();
    }

    if (!dbus_util::validateDBusInterfaceSegments(itemType))
    {
        lg2::error(
            "item Type '{TYPE}' is not a valid D-Bus interface segment(s)",
            "TYPE", itemType);
        return std::nullopt;
    }

    sdbusplus::object_path ifacePath =
        recordPath(objectPath, findName->second.get<std::string>());

    // The interfaces of the record's nested objects are published before the
    // record's own, so check the record first and leave out all of them if it
    // cannot be published.
    const std::string recordIface =
        schema_dbus_types::recordInterface(itemType);
    if (!dbus_interface.convertSchemaTypes(recordIface, item))
    {
        lg2::error("Leaving out {NAME} of {BOARD}", "NAME", findName->second,
                   "BOARD", configNameOrig);
        return std::nullopt;
    }

    if (itemType == "BMC")
    {
        std::shared_ptr<sdbusplus::asio::dbus_interface> bmcIface =
            dbus_interface.createInterface(
                ifacePath,
                sdbusplus::common::xyz::openbmc_project::inventory::item::Bmc::
                    interface,
                configNameOrig);
        dbus_interface.populateInterfaceFromJson(
            systemConfiguration, configPointerPath, bmcIface, item, recordIface,
            getPermission(itemType));
    }
    else if (itemType == "System")
    {
        std::shared_ptr<sdbusplus::asio::dbus_interface> systemIface =
            dbus_interface.createInterface(
                ifacePath,
                sdbusplus::common::xyz::openbmc_project::inventory::item::
                    System::interface,
                configNameOrig);
        dbus_interface.populateInterfaceFromJson(
            systemConfiguration, configPointerPath, systemIface, item,
            recordIface, getPermission(itemType));
    }

    for (const auto& [name, config] : item)
    {
        if (!postConfigurationRecord(
                name, config, configNameOrig, itemType,
                configPointerPath.withExposesIndexAndName(exposesIndex, name),
                ifacePath))
        {
            break;
        }
    }

    std::shared_ptr<sdbusplus::asio::dbus_interface> itemIface =
        dbus_interface.createInterface(ifacePath, recordIface, configNameOrig);

    dbus_interface.populateInterfaceFromJson(
        systemConfiguration, configPointerPath, itemIface, item, recordIface,
        getPermission(itemType));

    topology.addBoard(objectPath, configType, item);

    if (!itemIface->is_initialized())
    {
        return std::nullopt;
    }
    return ifacePath;
}

bool EntityManager::postConfigurationRecord(
    const std::string& name, const nlohmann::json& config,
    const std::string& configNameOrig, const std::string& itemType,
    const ConfigPointer& configPtr, const sdbusplus::object_path& ifacePath)
{
    if (const auto* configObj =
            config.get_ptr<const nlohmann::json::object_t*>())
    {
        std::string ifaceName = "xyz.openbmc_project.Configuration.";
        ifaceName.append(itemType).append(".").append(name);

        std::shared_ptr<sdbusplus::asio::dbus_interface> objectIface =
            dbus_interface.createInterface(ifacePath, ifaceName,
                                           configNameOrig);

        dbus_interface.populateInterfaceFromJson(
            systemConfiguration, configPtr, objectIface, *configObj,
            std::nullopt, getPermission(name));
    }
    else if (config.type() == nlohmann::json::value_t::array)
    {
        size_t index = 0;
        if (config.empty())
        {
            return true;
        }
        bool isLegal = true;
        auto type = config[0].type();
        if (type != nlohmann::json::value_t::object)
        {
            return true;
        }

        // verify legal json
        for (const auto& arrayItem : config)
        {
            if (arrayItem.type() != type)
            {
                isLegal = false;
                break;
            }
        }
        if (!isLegal)
        {
            lg2::error("dbus format error {JSON}", "JSON", config);
            return false;
        }

        for (const auto& arrayItem : config)
        {
            const nlohmann::json::object_t* arrayItemObj =
                arrayItem.get_ptr<const nlohmann::json::object_t*>();

            std::string ifaceName = "xyz.openbmc_project.Configuration.";
            ifaceName.append(itemType).append(".").append(name);
            ifaceName.append(std::to_string(index));

            std::shared_ptr<sdbusplus::asio::dbus_interface> objectIface =
                dbus_interface.createInterface(ifacePath, ifaceName,
                                               configNameOrig);

            dbus_interface.populateInterfaceFromJson(
                systemConfiguration, configPtr.withArrayIndex(index),
                objectIface, *arrayItemObj, std::nullopt, getPermission(name));
            index++;
        }
    }

    return true;
}

static void pruneDevice(const SystemConfiguration& systemConfiguration,
                        std::unordered_set<std::string>& cachedBaseline,
                        const std::string& name, const EMConfig& device)
{
    if (systemConfiguration.contains(name) || !cachedBaseline.contains(name))
    {
        return;
    }

    logDeviceRemoved(name, device, cachedBaseline);
}

void EntityManager::startRemovedTimer(boost::asio::steady_timer& timer)
{
    if (systemConfiguration.empty() || lastConfig.empty())
    {
        return; // not ready yet
    }
    if (scannedPowerOn)
    {
        return;
    }

    if (!powerStatus.isPowerOn() && scannedPowerOff)
    {
        return;
    }

    timer.expires_after(std::chrono::seconds(10));
    timer.async_wait([this](const boost::system::error_code& ec) {
        if (ec == boost::asio::error::operation_aborted)
        {
            return;
        }

        bool powerOff = !powerStatus.isPowerOn();
        for (const auto& [name, device] : lastConfig)
        {
            pruneDevice(systemConfiguration, cachedBaseline, name, device);
        }

        scannedPowerOff = true;
        if (!powerOff)
        {
            scannedPowerOn = true;
        }
    });
}

void EntityManager::pruneConfiguration(const std::string& name,
                                       const EMConfig& device)
{
    lg2::debug("pruning configuration");

    dbus_interface.removeDeviceInterfaces(device);
    systemConfiguration.erase(name);
    std::optional<std::string> configType =
        em_utils::resolveConfigType(device.type);
    if (configType)
    {
        std::string boardName = device.name;
        topology.remove(
            em_utils::buildInventorySystemPath(boardName, *configType));
    }
    logDeviceRemoved(name, device, cachedBaseline);
}

bool EntityManager::removeInterfaces(
    const EMConfig& config,
    const std::function<bool(sdbusplus::asio::dbus_interface&)>& match)
{
    bool removed = false;
    auto& ifaces = dbus_interface.getDeviceInterfaces(config);
    std::erase_if(ifaces, [&](const auto& weakIface) {
        auto iface = weakIface.lock();
        if (!iface)
        {
            return true;
        }
        if (!match(*iface))
        {
            return false;
        }
        objServer.remove_interface(iface);
        removed = true;
        return true;
    });
    return removed;
}

void EntityManager::refreshPlatformRecords(
    const record_probe::Context& probeContext)
{
    for (auto&& [configId, config] : systemConfiguration)
    {
        for (size_t exposesIndex = 0; exposesIndex < config.recordProbes.size();
             ++exposesIndex)
        {
            if (!config.exposesRecords[exposesIndex].empty())
            {
                refreshPlatformRecord(configId, config, exposesIndex,
                                      probeContext);
            }
        }
    }
}

void EntityManager::refreshPlatformRecord(
    const std::string& configId, EMConfig& config, size_t exposesIndex,
    const record_probe::Context& probeContext)
{
    const nlohmann::json::object_t& item = config.exposesRecords[exposesIndex];
    RecordProbe& recordProbe = config.recordProbes[exposesIndex];
    const std::string& recordName =
        item.at("Name").get_ref<const std::string&>();

    // A disabled record is withdrawn like one whose Probe fails.
    const bool disabled = recordDisabled(item);
    const bool passes = !disabled &&
                        record_probe::recordPasses(recordProbe, probeContext);
    const std::optional<bool> passed =
        std::exchange(recordProbe.passed, passes);

    std::string pathName = config.name;
    const sdbusplus::object_path objectPath =
        em_utils::buildInventorySystemPath(pathName, "Platform");
    const sdbusplus::object_path ifacePath = recordPath(objectPath, recordName);

    auto board = item.find("Board");
    const auto* boardName = board == item.end()
                                ? nullptr
                                : board->second.get_ptr<const std::string*>();
    const bool boardFound =
        boardName != nullptr &&
        std::ranges::contains(probeContext.foundNames, *boardName);
    const bool boardChanged =
        std::exchange(recordProbe.boardFound, boardFound) != boardFound;

    if (passed == passes)
    {
        // The record stays, but the board its association points to may have
        // come or gone.
        if (recordProbe.published && boardChanged)
        {
            refreshDescribesAssoc(config, exposesIndex, ifacePath);
        }
        return;
    }

    if (!passes)
    {
        if (recordProbe.published)
        {
            withdrawPlatformRecord(config, ifacePath);
            recordProbe.published = false;
            lg2::info("{CONFIG} record {NAME} is withdrawn", "CONFIG",
                      config.name, "NAME", recordName);
        }
        else if (!passed.has_value() && !disabled)
        {
            lg2::info("{CONFIG} record {NAME} waits for its Probe", "CONFIG",
                      config.name, "NAME", recordName);
        }
        return;
    }

    std::optional<sdbusplus::object_path> itemPath = postExposesRecordsToDBus(
        item, exposesIndex, config.name, configId, objectPath, "Platform");
    if (!itemPath)
    {
        // Leave nothing of a record that could not be published.
        removeInterfaces(config, [&](auto& iface) {
            return iface.get_object_path() == ifacePath;
        });
        return;
    }
    dbus_interface.addConfigObject(*itemPath, config.name);
    postProbeConfig(*itemPath, recordName,
                    item.at("Type").get_ref<const std::string&>(),
                    recordProbe.probeStmt, config.name);
    refreshDescribesAssoc(config, exposesIndex, *itemPath);
    recordProbe.published = true;
    if (passed.has_value())
    {
        lg2::info("{CONFIG} record {NAME} is published", "CONFIG", config.name,
                  "NAME", recordName);
    }
}

void EntityManager::withdrawPlatformRecord(
    const EMConfig& config, const sdbusplus::object_path& ifacePath)
{
    removeInterfaces(config, [&](auto& iface) {
        return iface.get_object_path() == ifacePath &&
               iface.get_interface_name() !=
                   sdbusplus::common::xyz::openbmc_project::configuration::
                       Object::interface;
    });
    dbus_interface.removeConfigObject(ifacePath);
}

void EntityManager::publishNewConfiguration(
    const size_t& instance, const size_t count,
    boost::asio::steady_timer& timer, // Gerrit discussion:
    // https://gerrit.openbmc-project.xyz/c/openbmc/entity-manager/+/52316/6
    //
    // Discord discussion:
    // https://discord.com/channels/775381525260664832/867820390406422538/958048437729910854
    //
    // NOLINTNEXTLINE(performance-unnecessary-value-param)
    const SystemConfiguration newConfiguration)
{
    loadOverlays(newConfiguration, io);

    boost::asio::post(io, [this]() {
        if (!configCache.writeJsonFiles(systemConfiguration))
        {
            lg2::error("Error writing json files");
        }
    });

    boost::asio::post(io, [this, &instance, count, &timer, newConfiguration]() {
        postToDbus(newConfiguration);
        if (count == instance)
        {
            startRemovedTimer(timer);
        }
    });
}

void EntityManager::propertiesChangedCallbackDebounced(
    const size_t count, const boost::system::error_code& ec)
{
    lg2::debug("properties changed callback timer expired");
    if (ec == boost::asio::error::operation_aborted)
    {
        // we were cancelled
        return;
    }
    if (ec)
    {
        lg2::error("async wait error {ERR}", "ERR", ec.message());
        return;
    }

    if (propertiesChangedInProgress)
    {
        propertiesChangedCallback();
        return;
    }
    propertiesChangedInProgress = true;

    lg2::debug("properties changed callback in progress");

    SystemConfiguration oldConfiguration = systemConfiguration;
    auto missingConfigurations = std::make_shared<SystemConfiguration>();
    *missingConfigurations = systemConfiguration;

    auto perfScan = std::make_shared<scan::PerformScan>(
        *this, *missingConfigurations, configuration.configurations,
        [this, count, oldConfiguration, missingConfigurations](
            const MapperGetSubTreeResponse& dbusProbeObjects,
            const std::vector<std::string>& passedProbes) {
            onScanComplete(count, oldConfiguration, *missingConfigurations,
                           dbusProbeObjects, passedProbes);
        });
    perfScan->run();
}

void EntityManager::onScanComplete(
    size_t count, const SystemConfiguration& oldConfiguration,
    const SystemConfiguration& missingConfigurations,
    const MapperGetSubTreeResponse& dbusProbeObjects,
    const std::vector<std::string>& passedProbes)
{
    // this is something that since ac has been applied to the
    // bmc we saw, and we no longer see it
    for (const auto& [name, device] : missingConfigurations)
    {
        pruneConfiguration(name, device);
    }
    SystemConfiguration newConfiguration = systemConfiguration;

    deriveNewConfiguration(oldConfiguration, newConfiguration);

    for (const auto& [key, device] : newConfiguration)
    {
        if (!cachedBaseline.contains(key))
        {
            logDeviceAdded(device);
        }
    }

    record_probe::Context probeContext{.dbusProbeObjects = dbusProbeObjects,
                                       .foundNames = passedProbes};

    propertiesChangedInProgress = false;

    boost::asio::post(io, [this, newConfiguration, count,
                           probeContext{std::move(probeContext)}]() mutable {
        publishNewConfiguration(std::ref(propertiesChangedInstance), count,
                                std::ref(propertiesChangedTimer),
                                newConfiguration);
        // After the platforms themselves are published.
        boost::asio::post(io, [this, probeContext{std::move(probeContext)}] {
            refreshPlatformRecords(probeContext);
        });
    });
}

// main properties changed entry
void EntityManager::propertiesChangedCallback()
{
    lg2::debug("properties changed callback");
    propertiesChangedInstance++;
    size_t count = propertiesChangedInstance;

    propertiesChangedTimer.expires_after(std::chrono::milliseconds(500));

    // setup an async wait as we normally get flooded with new requests
    propertiesChangedTimer.async_wait(std::bind_front(
        &EntityManager::propertiesChangedCallbackDebounced, this, count));
}

// Check if InterfacesAdded payload contains an iface that needs probing.
static bool iaContainsProbeInterface(
    sdbusplus::message_t& msg,
    const std::unordered_set<std::string>& probeInterfaces)
{
    sdbusplus::object_path path;
    DBusObject interfaces;
    msg.read(path, interfaces);
    return std::ranges::any_of(interfaces | std::views::keys,
                               [&probeInterfaces](const auto& ifaceName) {
                                   return probeInterfaces.contains(ifaceName);
                               });
}

// Check if InterfacesRemoved payload contains an iface that needs probing.
static bool irContainsProbeInterface(
    const std::vector<std::string>& interfaces,
    const std::unordered_set<std::string>& probeInterfaces)
{
    return std::ranges::any_of(interfaces,
                               [&probeInterfaces](const auto& ifaceName) {
                                   return probeInterfaces.contains(ifaceName);
                               });
}

void EntityManager::handleCurrentConfigurationJson()
{
    if (EM_CACHE_CONFIGURATION &&
        em_utils::fwVersionIsSame(configCache.configurationOutDir,
                                  configCache.versionHashFile))
    {
        if (std::filesystem::is_regular_file(configCache.currentConfiguration))
        {
            // this file could just be deleted, but it's nice for debug
            std::filesystem::create_directory(tempConfigDir);
            std::filesystem::remove(lastConfiguration);
            std::filesystem::copy(configCache.currentConfiguration,
                                  lastConfiguration);
            std::filesystem::remove(configCache.currentConfiguration);

            std::ifstream jsonStream(lastConfiguration);
            if (jsonStream.good())
            {
                auto data = nlohmann::json::parse(jsonStream, nullptr, false);
                if (data.is_discarded())
                {
                    lg2::error("syntax error in {PATH}", "PATH",
                               lastConfiguration);
                }
                else
                {
                    std::optional<SystemConfiguration> optConfig =
                        systemConfigurationFromJson(data);
                    if (optConfig.has_value())
                    {
                        lastConfig = std::move(*optConfig);
                        for (const auto& [key, _] : lastConfig)
                        {
                            cachedBaseline.insert(key);
                        }
                    }
                    else
                    {
                        lg2::error("Failed parsing last json at {PATH}", "PATH",
                                   lastConfiguration);
                    }
                }
            }
            else
            {
                lg2::error("unable to open {PATH}", "PATH", lastConfiguration);
            }
        }
    }
    else
    {
        // not an error, just logging at this level to make it in the journal
        std::error_code ec;
        lg2::error("Clearing previous configuration");
        std::filesystem::remove(configCache.currentConfiguration, ec);
    }
}

void EntityManager::registerCallback(const sdbusplus::object_path& path)
{
    if (dbusMatches.contains(path))
    {
        return;
    }

    lg2::debug("creating PropertiesChanged match on {PATH}", "PATH", path);

    std::function<void(sdbusplus::message_t & message)> eventHandler =
        [&](sdbusplus::message_t&) { propertiesChangedCallback(); };

    sdbusplus::match match(
        static_cast<sdbusplus::bus_t&>(*systemBus),
        "type='signal',member='PropertiesChanged',path='" + path.string() + "'",
        eventHandler);
    dbusMatches.emplace(path, std::move(match));
}

// We need a poke from DBus for static providers that create all their
// objects prior to claiming a well-known name, and thus don't emit any
// org.freedesktop.DBus.Properties signals.  Similarly if a process exits
// for any reason, expected or otherwise, we'll need a poke to remove
// entities from DBus.
void EntityManager::initFilters(
    const std::unordered_set<std::string>& probeInterfaces)
{
    nameOwnerChangedMatch = std::make_unique<sdbusplus::match>(
        static_cast<sdbusplus::bus_t&>(*systemBus),
        sdbusplus::match_rules::nameOwnerChanged(),
        [this](sdbusplus::message_t& m) {
            auto [name, oldOwner,
                  newOwner] = m.unpack<std::string, std::string, std::string>();

            if (name.starts_with(':'))
            {
                // We should do nothing with unique-name connections.
                return;
            }

            propertiesChangedCallback();
        });

    // We also need a poke from DBus when new interfaces are created or
    // destroyed.
    interfacesAddedMatch = std::make_unique<sdbusplus::match>(
        static_cast<sdbusplus::bus_t&>(*systemBus),
        sdbusplus::match_rules::interfacesAdded(),
        [this, probeInterfaces](sdbusplus::message_t& msg) {
            if (iaContainsProbeInterface(msg, probeInterfaces))
            {
                propertiesChangedCallback();
            }
        });

    interfacesRemovedMatch = std::make_unique<sdbusplus::match>(
        static_cast<sdbusplus::bus_t&>(*systemBus),
        sdbusplus::match_rules::interfacesRemoved(),
        [this, probeInterfaces](sdbusplus::message_t& msg) {
            auto [path, interfaces] =
                msg.unpack<sdbusplus::object_path, std::vector<std::string>>();

            if (irContainsProbeInterface(interfaces, probeInterfaces))
            {
                // Clean up match on probe interface removal to avoid leaks
                dbusMatches.erase(path);
                propertiesChangedCallback();
            }
        });
}
