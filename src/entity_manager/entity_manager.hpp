// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation

#pragma once

#include "config_cache.hpp"
#include "configuration.hpp"
#include "dbus_interface.hpp"
#include "power_status_monitor.hpp"
#include "record_probe.hpp"
#include "system_configuration.hpp"
#include "topology.hpp"

#include <nlohmann/json.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>

#include <cstddef>
#include <flat_map>
#include <flat_set>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>

class EntityManager
{
  public:
    explicit EntityManager(
        std::shared_ptr<sdbusplus::asio::connection>& systemBus,
        boost::asio::io_context& io,
        const std::vector<std::filesystem::path>& configurationDirectories,
        const std::filesystem::path& schemaDirectory,
        std::filesystem::path configCacheDir = "/var/configuration");

    // disable copy
    EntityManager(const EntityManager&) = delete;
    EntityManager& operator=(const EntityManager&) = delete;

    // disable move
    EntityManager(EntityManager&&) = delete;
    EntityManager& operator=(EntityManager&&) = delete;

    ~EntityManager() = default;

    std::shared_ptr<sdbusplus::asio::connection> systemBus;
    sdbusplus::asio::object_server objServer;
    Configuration configuration;

    SystemConfiguration lastConfig;
    // What the Probes of platform records were last evaluated against.
    record_probe::Context lastProbeContext;
    // Keys of lastConfig for which no InventoryRemoved has been reported since
    // startup. The previous run already reported these devices, so they are
    // not reported as added again.
    std::unordered_set<std::string> cachedBaseline;
    nlohmann::json systemConfiguration;
    Topology topology;
    boost::asio::io_context& io;
    ConfigCache configCache;

    dbus_interface::EMDBusInterface dbus_interface;

    power::PowerStatusMonitor powerStatus;

    void propertiesChangedCallback();
    void propertiesChangedCallbackDebounced(
        size_t count, const boost::system::error_code& ec);
    void onScanComplete(size_t count, const nlohmann::json& oldConfiguration,
                        const nlohmann::json& missingConfigurations,
                        const MapperGetSubTreeResponse& dbusProbeObjects);

    void registerCallback(const sdbusplus::object_path& path);
    void publishNewConfiguration(const size_t& instance, size_t count,
                                 boost::asio::steady_timer& timer,
                                 nlohmann::json newConfiguration);
    void postToDbus(const nlohmann::json& newConfiguration);
    void postProbeConfig(const sdbusplus::object_path& objectPath,
                         const std::string& configName,
                         const std::string& configType,
                         const nlohmann::json& probe);
    void postBoardToDBus(
        const std::string& configId,
        const nlohmann::json::object_t& configObject,
        std::map<sdbusplus::object_path, std::string>& newObjects);
    // @returns the object the entry was published on, if it was
    std::optional<sdbusplus::object_path> postExposesRecordsToDBus(
        const nlohmann::json::object_t& item, size_t exposesIndex,
        const std::string& configNameOrig, const std::string& boardId,
        const sdbusplus::object_path& objectPath, const std::string& configType,
        const record_probe::Context* probeContext = nullptr);
    // Links the platform records at ifacePath to the board entries they name.
    void refreshDescribesAssoc(const std::string& configId,
                               const std::string& recordName,
                               const sdbusplus::object_path& ifacePath,
                               const record_probe::Context& probeContext);
    std::optional<sdbusplus::object_path> findBoardEntry(
        const std::string& boardName, const std::string& entryName) const;

    // @returns false on error
    bool postConfigurationRecord(
        const std::string& name, const nlohmann::json& config,
        const std::string& configNameOrig, const std::string& itemType,
        const ConfigPointer& configPtr,
        const sdbusplus::object_path& ifacePath);

    // @returns whether any interface matched
    bool removeInterfaces(
        const nlohmann::json& config,
        const std::function<bool(sdbusplus::asio::dbus_interface&)>& match);

    // Publishes or withdraws the records of published platforms whose Probe
    // changed result.
    void refreshPlatformRecords(const record_probe::Context& before,
                                const record_probe::Context& after,
                                const std::flat_set<std::string>& newConfigIds);
    void refreshPlatformRecord(
        const std::string& configId, const nlohmann::json& config,
        size_t exposesIndex, const nlohmann::json::object_t& item,
        const record_probe::Context& before,
        const record_probe::Context& after);
    void withdrawPlatformRecord(
        const std::string& configId, const nlohmann::json& config,
        const std::string& recordName, const sdbusplus::object_path& ifacePath,
        const std::string& type, const record_probe::Context& after);

    void pruneConfiguration(const std::string& name,
                            const nlohmann::json& device);

    void handleCurrentConfigurationJson();

  private:
    std::unique_ptr<sdbusplus::match> nameOwnerChangedMatch = nullptr;
    std::unique_ptr<sdbusplus::match> interfacesAddedMatch = nullptr;
    std::unique_ptr<sdbusplus::match> interfacesRemovedMatch = nullptr;

    bool scannedPowerOff = false;
    bool scannedPowerOn = false;

    bool propertiesChangedInProgress = false;
    boost::asio::steady_timer propertiesChangedTimer;
    size_t propertiesChangedInstance = 0;

    std::flat_map<sdbusplus::object_path, sdbusplus::match, std::less<>>
        dbusMatches;

    void startRemovedTimer(boost::asio::steady_timer& timer);

    void initFilters(const std::unordered_set<std::string>& probeInterfaces);
};
