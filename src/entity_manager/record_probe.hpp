#pragma once

#include "../utils.hpp"
#include "em_config.hpp"

#include <string>
#include <vector>

namespace record_probe
{

// What the Probe of a platform record is evaluated against: the D-Bus objects
// of the scan and the probes it passed, as for the Probe of a configuration.
struct Context
{
    MapperGetSubTreeResponse dbusProbeObjects;
    std::vector<std::string> foundNames;
};

// Check the final D-Bus path segments after template expansion.
bool validRecordNames(const EMConfig& config);

bool recordPasses(const ConfigProbe& recordProbe, const Context& context);

} // namespace record_probe
