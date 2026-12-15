#pragma once

#include "../utils.hpp"
#include "em_config.hpp"
#include "entity_manager.hpp"
#include "probe_lexer.hpp"
#include "system_configuration.hpp"

#include <systemd/sd-journal.h>

#include <nlohmann/json.hpp>
#include <sdbusplus/asio/object_server.hpp>

#include <flat_set>
#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <set>
#include <vector>

namespace probe
{
struct PerformProbe;
}

namespace scan
{
struct DBusDeviceDescriptor
{
    DBusInterface interface;
    std::string path;
};

using FoundDevices = std::vector<DBusDeviceDescriptor>;

struct PerformScan final : std::enable_shared_from_this<PerformScan>
{
    PerformScan(
        EntityManager& em, SystemConfiguration& missingConfigurations,
        std::vector<EMConfig>& configurations,
        std::function<void(const MapperGetSubTreeResponse&,
                           const std::vector<std::string>&)>&& callback);

    void updateSystemConfiguration(const EMConfig& recordRef,
                                   const std::string& probeName,
                                   FoundDevices& foundDevices);
    void run();
    ~PerformScan();
    EntityManager& _em;
    MapperGetSubTreeResponse dbusProbeObjects;
    std::vector<std::string> passedProbes;

  private:
    // Walk _configurations, dropping already-probed entries. Start a
    // PerformProbe for each remaining one. Collects the D-Bus interfaces to
    // look up into dbusProbeInterfaces / dbusProbePointers.
    void processConfigurations(
        std::flat_set<std::string, std::less<>>& dbusProbeInterfaces,
        std::vector<std::shared_ptr<probe::PerformProbe>>& dbusProbePointers);

    SystemConfiguration& _missingConfigurations;
    std::vector<EMConfig> _configurations;
    // Given the D-Bus objects and passed probes of the scan, for the Probes
    // of platform records.
    std::function<void(const MapperGetSubTreeResponse&,
                       const std::vector<std::string>&)>
        _callback;
    bool _passed = false;
};

namespace detail
{
// Resolve configuration templates and apply expose actions. The configuration
// is published temporarily for same-configuration references; callers must
// publish the final record after applying actions.
void applyTemplatesAndExposeActions(
    const std::string& recordName, EMConfig& record,
    const DBusObject& dbusObject, size_t foundDeviceIdx,
    std::optional<std::string>& replaceStr,
    SystemConfiguration& systemConfiguration);

std::string getRecordName(const DBusInterface& probe,
                          const std::string& probeName);
void restorePersistedConfigurations(
    FoundDevices& foundDevices, const std::string& probeName,
    SystemConfiguration& systemConfiguration,
    const SystemConfiguration& lastConfig,
    SystemConfiguration& missingConfigurations,
    std::vector<std::string>& passedProbes, std::set<nlohmann::json>& usedNames,
    std::list<size_t>& indexes);

// Apply a matched record to one found device, registering its resolved Name in
// passedProbes so that FOUND() can match it.
void updateSystemConfigurationForDevice(
    const EMConfig& recordRef, const std::string& probeName,
    const DBusDeviceDescriptor& device,
    const MapperGetSubTreeResponse& dbusProbeObjects,
    SystemConfiguration& systemConfiguration, Topology& topology,
    SystemConfiguration& missingConfigurations,
    std::vector<std::string>& passedProbes, std::set<nlohmann::json>& usedNames,
    std::list<size_t>& indexes, std::optional<std::string>& replaceStr);
} // namespace detail

} // namespace scan
