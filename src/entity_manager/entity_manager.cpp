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
#include "overrides.hpp"
#include "perform_scan.hpp"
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
#include <xyz/openbmc_project/Inventory/Item/Bmc/common.hpp>
#include <xyz/openbmc_project/Inventory/Item/common.hpp>

#include <filesystem>
#include <flat_map>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <regex>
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
    dbus_interface(
        io, objServer, schemaDirectory, configCache,
        [this](const nlohmann::json::object_t* added) {
            reapplyOverrides(added);
        },
        [this](dbus_interface::OverrideInput input, const ConfigPointer& target,
               const nlohmann::json& value) {
            return writeOverrideInput(input, target, value);
        }),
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
    const std::string& configType, const std::vector<std::string>& probeStmt)
{
    std::shared_ptr<sdbusplus::asio::dbus_interface> iface =
        dbus_interface.createInterface(
            objectPath, "xyz.openbmc_project.Configuration.Probe", configName);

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
                    configValues.probeStmt);

    // Exposes records and Extra records are both published on child object
    // paths named by their Name. Extra records are posted first and reserve
    // their sanitized Names so colliding Exposes records are skipped.
    std::set<std::string> takenChildNames;

    // Publish the configuration's own interfaces on the object path, and
    // named Extra records on child object paths below it.
    for (const auto& extra : configValues.extraObjects)
    {
        if (extra.isChildObject())
        {
            postExtraObjectToDBus(extra, configNameOrig, configId, objectPath,
                                  takenChildNames);
            continue;
        }
        for (const auto& [propName, propValue] : extra.interfaces)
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
        const ExposesRecord& record = configValues.exposesRecords[exposesIndex];
        if (record.deleted())
        {
            continue;
        }
        std::optional<sdbusplus::object_path> itemPath =
            postExposesRecordsToDBus(
                record, exposesIndex, configNameOrig, configId, objectPath,
                configType, takenChildNames,
                configValues.addedAtRuntime.contains(exposesIndex));
        if (itemPath)
        {
            dbus_interface.addConfigObject(*itemPath, configNameOrig);
        }
    }

    newObjects.emplace(objectPath, configNameOrig);
}

std::optional<sdbusplus::object_path> EntityManager::postExposesRecordsToDBus(
    const ExposesRecord& record, size_t exposesIndex,
    const std::string& configNameOrig, const std::string& boardId,
    const sdbusplus::object_path& objectPath, const std::string& configType,
    const std::set<std::string>& takenChildNames, bool addedAtRuntime)
{
    const ConfigPointer configPointerPath(boardId, exposesIndex);
    const nlohmann::json::object_t& item = record.json;

    const std::string* name = record.name();
    if (name == nullptr)
    {
        lg2::error("cannot find name in field {ITEM}", "ITEM",
                   nlohmann::json(item));
        return std::nullopt;
    }
    auto findStatus = item.find("Status");
    // if status is not found it is assumed to be status = 'okay'
    if (findStatus != item.end())
    {
        if (findStatus->second == "disabled")
        {
            return std::nullopt;
        }
    }
    const std::string* type = record.type();
    std::string itemType = type == nullptr ? "unknown" : *type;

    if (!dbus_util::validateDBusInterfaceSegments(itemType))
    {
        lg2::error(
            "item Type '{TYPE}' is not a valid D-Bus interface segment(s)",
            "TYPE", itemType);
        return std::nullopt;
    }

    const std::string itemName = dbus_util::sanitizeForDBusPathSegment(*name);

    if (takenChildNames.contains(itemName))
    {
        lg2::error(
            "Exposes record {NAME} of {BOARD} collides with an Extra record, "
            "skipping",
            "NAME", itemName, "BOARD", configNameOrig);
        return std::nullopt;
    }

    sdbusplus::object_path ifacePath = objectPath / itemName;

    // The interfaces of the record's nested objects are published before the
    // record's own, so check the record first and leave out all of them if it
    // cannot be published.
    const std::string recordIface =
        schema_dbus_types::recordInterface(itemType);
    if (!dbus_interface.convertSchemaTypes(recordIface, item))
    {
        lg2::error("Leaving out {NAME} of {BOARD}", "NAME", itemName, "BOARD",
                   configNameOrig);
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
        addedAtRuntime ? sdbusplus::asio::PropertyPermission::readWrite
                       : getPermission(itemType));

    topology.addBoard(objectPath, configType, item);

    if (!itemIface->is_initialized())
    {
        return std::nullopt;
    }
    return ifacePath;
}

void EntityManager::postExtraObjectToDBus(
    const ExtraObject& extraObject, const std::string& configNameOrig,
    const std::string& boardId, const sdbusplus::object_path& objectPath,
    std::set<std::string>& takenChildNames)
{
    const std::string itemName = dbus_util::sanitizeForDBusPathSegment(
        extraObject.name.value_or(std::string{}));
    if (itemName.empty())
    {
        lg2::error("Extra record of {BOARD} has an empty Name", "BOARD",
                   configNameOrig);
        return;
    }

    if (!takenChildNames.insert(itemName).second)
    {
        lg2::error("Extra record {NAME} of {BOARD} collides with another Extra "
                   "record, skipping",
                   "NAME", itemName, "BOARD", configNameOrig);
        return;
    }

    const sdbusplus::object_path ifacePath = objectPath / itemName;
    const ConfigPointer configPtr(boardId);

    for (const auto& [intfName, intfObj] : extraObject.interfaces)
    {
        if (!dbus_interface.convertSchemaTypes(intfName, intfObj))
        {
            lg2::error("Leaving out {INTF} at {PATH}", "INTF", intfName, "PATH",
                       ifacePath);
            continue;
        }
        std::shared_ptr<sdbusplus::asio::dbus_interface> iface =
            dbus_interface.createInterface(ifacePath, intfName, configNameOrig);
        dbus_interface.populateInterfaceFromJson(systemConfiguration, configPtr,
                                                 iface, intfObj, intfName);
    }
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
        bool platformRemoved = false;
        for (const auto& [name, device] : lastConfig)
        {
            platformRemoved |= overrides::platformRemoved(
                name, device, systemConfiguration, cachedBaseline);
            pruneDevice(systemConfiguration, cachedBaseline, name, device);
        }

        scannedPowerOff = true;
        if (!powerOff)
        {
            scannedPowerOn = true;
        }
        if (platformRemoved)
        {
            reapplyOverrides();
            // A platform can disappear without another scan to save the
            // restored values.
            if (!configCache.writeJsonFiles(systemConfiguration))
            {
                lg2::error("Error writing json files");
            }
        }
    });
}

// These devices were not removed, only their records changed, so they are
// published again without being logged as removed and added.
void EntityManager::republishChanged(
    const std::vector<std::string>& changed,
    const SystemConfiguration& oldConfiguration,
    SystemConfiguration& newConfiguration)
{
    for (const std::string& key : changed)
    {
        dbus_interface.removeDeviceInterfaces(oldConfiguration.at(key));
        newConfiguration.insert_or_assign(key, systemConfiguration.at(key));
    }
}

// No scan follows a runtime edit or the removal of a cached platform.
// Recompute before the caller saves so the cache includes the new values
// and drops any saved values for records that were deleted.
void EntityManager::reapplyOverrides(const nlohmann::json::object_t* added)
{
    queueRepublish(
        overrides::apply(systemConfiguration, systemConfiguration, lastConfig,
                         cachedBaseline, dbus_interface.schemaTypes(), added));
}

void EntityManager::queueRepublish(std::vector<std::string> changed)
{
    if (changed.empty())
    {
        return;
    }
    if (propertiesChangedInProgress)
    {
        republishAfterScan.insert(changed.begin(), changed.end());
        return;
    }

    // Posted, since AddObject and Delete call this from a method of an
    // interface that publishing its board again removes. Not through
    // publishNewConfiguration: it starts the timer that a pending scan waits
    // on, and nothing an Override sets creates a device.
    boost::asio::post(io, [this, changed{std::move(changed)}]() mutable {
        std::erase_if(changed, [this](const std::string& key) {
            return !systemConfiguration.contains(key);
        });
        SystemConfiguration newConfiguration;
        republishChanged(changed, systemConfiguration, newConfiguration);
        postToDbus(newConfiguration);
    });
}

bool EntityManager::writeOverrideInput(dbus_interface::OverrideInput input,
                                       const ConfigPointer& pointer,
                                       const nlohmann::json& value)
{
    auto config = systemConfiguration.find(pointer.boardId);
    if (config == systemConfiguration.end() || !pointer.exposesIndex ||
        !pointer.propertyName ||
        *pointer.exposesIndex >= config->second.exposesRecords.size())
    {
        return false;
    }
    const auto& current =
        config->second.exposesRecords[*pointer.exposesIndex].json;
    const std::string& name = *pointer.propertyName;
    const bool selector = input == dbus_interface::OverrideInput::selector;
    if (selector && current.contains(name) &&
        overrides::sameSelectorValue(name, current.at(name), value))
    {
        return dbus_interface::writeProperty(pointer, value,
                                             systemConfiguration, configCache);
    }

    // A single reference or selector can change records on other boards.
    // Keep those changes private until the cache accepts them together.
    SystemConfiguration next = systemConfiguration;
    EMConfig& board = next.at(pointer.boardId);
    auto& record = board.exposesRecords[*pointer.exposesIndex].json;
    // Changing the selector first would lose the key for the saved values.
    const bool tookBack = selector && overrides::takeBack(board, record);
    if (!setJsonFromPointer(pointer, value, next))
    {
        return false;
    }
    if (!selector)
    {
        const auto field = std::pair{*pointer.exposesIndex, name};
        auto& cleared = board.clearedReferences;
        if (value.empty())
        {
            cleared.insert(field);
        }
        else
        {
            cleared.erase(field);
        }
    }
    auto changed = overrides::apply(
        next, systemConfiguration, lastConfig, cachedBaseline,
        dbus_interface.schemaTypes(), selector ? &record : nullptr);
    // Include a name restored by takeBack since apply sees it already restored.
    if (tookBack && !std::ranges::contains(changed, pointer.boardId))
    {
        changed.push_back(pointer.boardId);
    }
    if (!configCache.writeJsonFiles(next))
    {
        lg2::error("error setting json file");
        return false;
    }
    systemConfiguration.swap(next);
    queueRepublish(std::move(changed));
    return true;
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
        // postBoardToDBus reads the live records, so a write between scan
        // completion and this callback is already covered for these boards.
        std::erase_if(republishAfterScan, [&](const auto& key) {
            return newConfiguration.contains(key);
        });
        postToDbus(newConfiguration);
        propertiesChangedInProgress = false;
        queueRepublish({republishAfterScan.begin(), republishAfterScan.end()});
        republishAfterScan.clear();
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
        [this, count, oldConfiguration, missingConfigurations]() {
            onScanComplete(count, oldConfiguration, *missingConfigurations);
        });
    perfScan->run();
}

void EntityManager::onScanComplete(
    size_t count, const SystemConfiguration& oldConfiguration,
    const SystemConfiguration& missingConfigurations)
{
    // this is something that since ac has been applied to the
    // bmc we saw, and we no longer see it
    for (const auto& [name, device] : missingConfigurations)
    {
        pruneConfiguration(name, device);
    }
    std::vector<std::string> changed =
        overrides::apply(systemConfiguration, oldConfiguration, lastConfig,
                         cachedBaseline, dbus_interface.schemaTypes());
    for (const std::string& key : std::exchange(republishAfterScan, {}))
    {
        if (oldConfiguration.contains(key) &&
            systemConfiguration.contains(key) &&
            !std::ranges::contains(changed, key))
        {
            changed.push_back(key);
        }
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

    republishChanged(changed, oldConfiguration, newConfiguration);

    propertiesChangedInProgress = true;
    boost::asio::post(io, [this, newConfiguration, count] {
        publishNewConfiguration(std::ref(propertiesChangedInstance), count,
                                std::ref(propertiesChangedTimer),
                                newConfiguration);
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
