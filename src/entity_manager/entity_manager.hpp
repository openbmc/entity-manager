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
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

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
    // Keys of lastConfig for which no InventoryRemoved has been reported since
    // startup. The previous run already reported these devices, so they are
    // not reported as added again.
    std::unordered_set<std::string> cachedBaseline;
    // map of board id -> EM config (with template vars replaced)
    SystemConfiguration systemConfiguration;
    Topology topology;
    boost::asio::io_context& io;
    ConfigCache configCache;

    dbus_interface::EMDBusInterface dbus_interface;

    power::PowerStatusMonitor powerStatus;

    void propertiesChangedCallback();
    void propertiesChangedCallbackDebounced(
        size_t count, const boost::system::error_code& ec);
    void onScanComplete(size_t count,
                        const SystemConfiguration& oldConfiguration,
                        const SystemConfiguration& missingConfigurations,
                        const MapperGetSubTreeResponse& dbusProbeObjects,
                        const std::vector<std::string>& passedProbes);

    void registerCallback(const sdbusplus::object_path& path);
    void publishNewConfiguration(const size_t& instance, size_t count,
                                 boost::asio::steady_timer& timer,
                                 SystemConfiguration newConfiguration);
    void postToDbus(const SystemConfiguration& newConfiguration);
    void postProbeConfig(const sdbusplus::object_path& objectPath,
                         const std::string& configName,
                         const std::string& configType,
                         const std::vector<std::string>& probeStmt,
                         const std::string& parent);
    void postBoardToDBus(
        const std::string& configId, const EMConfig& configObject,
        std::map<sdbusplus::object_path, std::string>& newObjects);
    // @returns the object the entry was published on, if it was
    std::optional<sdbusplus::object_path> postExposesRecordsToDBus(
        const nlohmann::json::object_t& item, size_t exposesIndex,
        const std::string& configNameOrig, const std::string& boardId,
        const sdbusplus::object_path& objectPath,
        const std::string& configType);

    // Links a platform record to the entry of the board it names.
    void refreshDescribesAssoc(const EMConfig& config, size_t exposesIndex,
                               const sdbusplus::object_path& ifacePath);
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
        const EMConfig& config,
        const std::function<bool(sdbusplus::asio::dbus_interface&)>& match);

    // Publishes or withdraws the records of platforms whose Probe changed
    // result.
    void refreshPlatformRecords(const record_probe::Context& probeContext);
    void refreshPlatformRecord(const std::string& configId, EMConfig& config,
                               size_t exposesIndex,
                               const record_probe::Context& probeContext);
    void withdrawPlatformRecord(const EMConfig& config,
                                const sdbusplus::object_path& ifacePath);

    void pruneConfiguration(const std::string& name, const EMConfig& device);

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
