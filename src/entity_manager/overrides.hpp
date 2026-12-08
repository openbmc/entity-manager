#pragma once

#include "schema_dbus_types.hpp"
#include "system_configuration.hpp"

#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace overrides
{

// Sets the values that the Overrides of platform configurations state in the
// records of other configurations, so they are published and persisted as part
// of those records. It is called when a scan completes, and when the records or
// the platforms that are present change without a scan. Each call works out
// the value each property should have from the Overrides that count as
// present. What a record was given is kept in its configuration, so a value
// goes back to the one the record had when no Overrides state it any more.
//
// A sensor name is not applied when it would leave a reference of the record's
// own configuration without its sensor, when a reference of any configuration
// is a regular expression and not a name, or when another record ends up with
// the same name. Names are compared as they are published, with spaces as
// underscores, and all of them are decided before a value is written, so the
// result does not depend on the order of the configurations. A reference of
// another configuration to the old name is reported and the name still
// changes, since that configuration is not the platform's to rewrite.
//
// An unchanged override leaves runtime edits such as a persisted threshold
// in place. A cached platform
// configuration counts as present until it is reported removed, so the scan
// that runs before its platform is found takes nothing back.
//
// added is the record that AddObject added or whose Type, Bus or Address
// changed, if the call follows one of those. When it is now selected like
// another record, the values that were saved are that other record's.
//
// Returns the keys of the configurations that changed and that
// oldConfiguration has, since one it does not have is new to the caller and
// published with its values anyway.
std::vector<std::string> apply(
    SystemConfiguration& systemConfiguration,
    const SystemConfiguration& oldConfiguration,
    const SystemConfiguration& lastConfig,
    const std::unordered_set<std::string>& cachedBaseline,
    const schema_dbus_types::SchemaDBusTypes& schemas,
    const nlohmann::json::object_t* added = nullptr);

// Restating a position must not undo runtime edits to the selected record.
bool sameSelectorValue(std::string_view name, const nlohmann::json& current,
                       const nlohmann::json& next);

// Takes back what Overrides set in a record whose Type, Bus or Address is about
// to be written. What is saved is found by those three, so it could not be
// taken back once they differ, and apply then gives the record what its new
// ones select.
//
// @returns whether the record changed
bool takeBack(EMConfig& config, nlohmann::json::object_t& record);

// Whether a cached platform configuration that states Overrides was never found
// again. The caller asks before it takes the configuration out of the baseline,
// so this is true once per removal, which is when the records it changed have
// to be published again.
bool platformRemoved(const std::string& name, const EMConfig& platform,
                     const SystemConfiguration& systemConfiguration,
                     const std::unordered_set<std::string>& cachedBaseline);

} // namespace overrides
