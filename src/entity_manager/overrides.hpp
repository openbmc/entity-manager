#pragma once

#include "schema_dbus_types.hpp"
#include "system_configuration.hpp"

#include <string>
#include <unordered_set>
#include <vector>

namespace overrides
{

// Sets the values that the Overrides of platform configurations state in the
// records of other configurations, so they are published and persisted as part
// of those records. Every scan works out the value each property should have
// from the Overrides that count as present. What a record was given is kept in
// its configuration, so a value goes back to the one the record had when no
// Overrides state it any more.
//
// A sensor name is not changed while something that refers to the old one
// would be left behind: that is the case for a reference of the record's own
// configuration, and for a new name that another sensor already has or that a
// reference of any configuration matches only after the change. A reference of
// another configuration to the old name is reported and the name still
// changes, since that configuration is not the platform's to rewrite.
//
// A value the record already has from the last time stays, whatever it was
// changed to at runtime, such as a persisted threshold. A cached platform
// configuration counts as present until it is reported removed, so the scan
// that runs before its platform is found takes nothing back.
//
// Returns the keys of configurations that were published before this scan
// and changed, so the caller can publish them again.
std::vector<std::string> apply(
    SystemConfiguration& systemConfiguration,
    const SystemConfiguration& oldConfiguration,
    const SystemConfiguration& lastConfig,
    const std::unordered_set<std::string>& cachedBaseline,
    const schema_dbus_types::SchemaDBusTypes& schemas);

// Whether a cached platform configuration that states Overrides was never found
// again. The caller asks before it takes the configuration out of the baseline,
// so this is true once per removal, which is when the records it changed have
// to be published again.
bool platformRemoved(const std::string& name, const EMConfig& platform,
                     const SystemConfiguration& systemConfiguration,
                     const std::unordered_set<std::string>& cachedBaseline);

} // namespace overrides
