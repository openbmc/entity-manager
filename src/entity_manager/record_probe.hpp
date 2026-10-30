#pragma once

#include "../utils.hpp"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

namespace record_probe
{

// What the Probe of a platform record is evaluated against: the D-Bus objects
// of the scan and the names of the configurations it found.
struct Context
{
    MapperGetSubTreeResponse dbusProbeObjects;
    std::vector<std::string> foundNames;
};

Context makeContext(const MapperGetSubTreeResponse& dbusProbeObjects,
                    const nlohmann::json& systemConfiguration);

// A record without a Probe does not pass, as every platform record has one.
bool recordPasses(const nlohmann::json::object_t& record,
                  const Context& context);

enum class Change
{
    none,
    publish,
    withdraw,
};

Change recordChange(const nlohmann::json::object_t& record,
                    const Context& before, const Context& after);

} // namespace record_probe
