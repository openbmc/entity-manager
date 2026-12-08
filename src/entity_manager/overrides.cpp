#include "overrides.hpp"

#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <optional>
#include <regex>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace overrides
{

namespace
{

struct ActiveEntry
{
    const EMOverride& entry;
};

const nlohmann::json* findValue(const nlohmann::json::object_t& record,
                                const std::string& key)
{
    auto it = record.find(key);
    return it == record.end() ? nullptr : &it->second;
}

// A record is picked by its type, bus and address, whichever name the vendor
// gave it, since a vendor file may rename its records.
bool selects(const EMOverride& entry, const nlohmann::json::object_t& record)
{
    const nlohmann::json* type = findValue(record, "Type");
    const nlohmann::json* bus = findValue(record, "Bus");
    const nlohmann::json* address = findValue(record, "Address");
    return type != nullptr && bus != nullptr && address != nullptr &&
           *type == entry.targetType && *bus == entry.bus &&
           *address == entry.address;
}

// An expanded record holds a number that a template computed as signed or
// unsigned, so both compare as the number.
std::optional<uint64_t> asUnsigned(const nlohmann::json* value)
{
    if (value == nullptr || !value->is_number_integer())
    {
        return std::nullopt;
    }
    if (value->is_number_unsigned())
    {
        return value->get<uint64_t>();
    }
    const int64_t number = value->get<int64_t>();
    return number < 0 ? std::nullopt
                      : std::optional<uint64_t>(static_cast<uint64_t>(number));
}

// A record is identified by what Overrides select it by, since its position in
// its configuration changes (see EMConfig::overriddenValues).
std::optional<std::string> keyOf(const nlohmann::json::object_t& record)
{
    const nlohmann::json* type = findValue(record, "Type");
    std::optional<uint64_t> bus = asUnsigned(findValue(record, "Bus"));
    std::optional<uint64_t> address = asUnsigned(findValue(record, "Address"));
    if (type == nullptr || !type->is_string() || !bus.has_value() ||
        !address.has_value())
    {
        return std::nullopt;
    }
    return EMConfig::overriddenKey(type->get<std::string>(), *bus, *address);
}

// The Overrides of every configuration that counts as present. A cached one
// still counts until it is reported removed, so a scan that has not found its
// platform yet does not take the values back.
std::vector<const EMConfig*> activeHolders(
    const SystemConfiguration& systemConfiguration,
    const SystemConfiguration& lastConfig,
    const std::unordered_set<std::string>& cachedBaseline)
{
    std::vector<const EMConfig*> holders;
    for (const auto& [key, config] : systemConfiguration)
    {
        if (!config.overrides.empty())
        {
            holders.push_back(&config);
        }
    }
    for (const auto& [key, config] : lastConfig)
    {
        if (!config.overrides.empty() && !systemConfiguration.contains(key) &&
            cachedBaseline.contains(key))
        {
            holders.push_back(&config);
        }
    }
    return holders;
}

// A platform configuration describes one system, so the same Overrides from
// several instances of it would set every property twice. The instances of one
// file are found by comparing content, since a configuration key is a hash
// that cannot be turned back into the file.
std::vector<ActiveEntry> activeEntries(
    const std::vector<const EMConfig*>& holders,
    const SystemConfiguration& systemConfiguration)
{
    std::vector<ActiveEntry> entries;
    for (const EMConfig* holder : holders)
    {
        const auto copies =
            std::ranges::count_if(holders, [holder](const EMConfig* other) {
                return other->probeStmt == holder->probeStmt &&
                       other->overrides == holder->overrides;
            });
        if (copies > 1)
        {
            lg2::error(
                "{COUNT} instances of {NAME} carry its Overrides, applying none",
                "COUNT", copies, "NAME", holder->name);
            continue;
        }
        for (const EMOverride& entry : holder->overrides)
        {
            // Which of several records the entry means cannot be told, and
            // applying it to all of them would give each the values of one.
            size_t selected = 0;
            for (const auto& [key, config] : systemConfiguration)
            {
                selected += std::ranges::count_if(
                    config.exposesRecords,
                    [&entry](const nlohmann::json::object_t& record) {
                        return selects(entry, record);
                    });
            }
            if (selected > 1)
            {
                lg2::error("Override {NAME} of {BOARD} selects {COUNT} "
                           "records, applying none",
                           "NAME", entry.name, "BOARD", holder->name, "COUNT",
                           selected);
                continue;
            }
            entries.push_back({entry});
        }
    }
    return entries;
}

bool hasKey(const nlohmann::json::object_t& record, const std::string& key)
{
    return record.contains(key);
}

// Thresholds replace the array of the record as a whole and dbus-sensors
// reads each entry's Index as the sensor it belongs to: 1 is Name, k is
// Name{k-1}, and 2 and 3 are also NamePressure and NameHumidity. An Index no
// sensor of the record has, or a temp channel that Labels leaves out, would
// replace the working thresholds and leave the entry without a sensor.
bool thresholdsFit(const nlohmann::json::object_t& record,
                   const nlohmann::json& thresholds)
{
    const nlohmann::json* labels = findValue(record, "Labels");
    for (const nlohmann::json& threshold : thresholds)
    {
        auto it = threshold.find("Index");
        const std::optional<uint64_t> found =
            it == threshold.end() ? std::nullopt : asUnsigned(&*it);
        if (!found.has_value() || *found == 0)
        {
            return false;
        }
        const uint64_t index = *found;
        if ((index == 2 && hasKey(record, "NamePressure")) ||
            (index == 3 && hasKey(record, "NameHumidity")))
        {
            continue;
        }
        for (uint64_t k = 1; k < index; ++k)
        {
            if (!hasKey(record, "Name" + std::to_string(k)))
            {
                return false;
            }
        }
        if (!hasKey(record, "Name"))
        {
            return false;
        }
        if (labels != nullptr && labels->is_array() &&
            !std::ranges::contains(
                *labels, nlohmann::json("temp" + std::to_string(index))))
        {
            return false;
        }
    }
    return true;
}

// The value each property of the record should have, from the entries that
// select it. A property that two entries set has none, since neither is more
// right than the other.
std::map<std::string, const nlohmann::json*> wantedValues(
    const std::vector<ActiveEntry>& entries,
    const nlohmann::json::object_t& record, const std::string& board)
{
    std::map<std::string, const nlohmann::json*> wanted;
    std::set<std::string> overlapping;
    for (const ActiveEntry& active : entries)
    {
        if (!selects(active.entry, record))
        {
            continue;
        }
        for (const auto& [property, value] : active.entry.properties)
        {
            if (overlapping.contains(property) || wanted.contains(property))
            {
                lg2::error("Several Overrides set {PROPERTY} of {NAME} of "
                           "{BOARD}, applying none of them",
                           "PROPERTY", property, "NAME", record.at("Name"),
                           "BOARD", board);
                wanted.erase(property);
                overlapping.insert(property);
                continue;
            }
            wanted.emplace(property, &value);
        }
    }
    auto thresholds = wanted.find("Thresholds");
    if (thresholds != wanted.end() &&
        !thresholdsFit(record, *thresholds->second))
    {
        lg2::error("The Thresholds of an Override do not fit the sensors of "
                   "{NAME} of {BOARD}, applying none of them",
                   "NAME", record.at("Name"), "BOARD", board);
        wanted.erase(thresholds);
    }
    return wanted;
}

bool isNameKey(const std::string& property)
{
    static const std::regex name(R"(^Name([1-9][0-9]*)?$)");
    return std::regex_match(property, name);
}

// pid-control replaces spaces in a name with underscores, so names that differ
// only in spaces are the same sensor to a reference.
std::string normalized(std::string name)
{
    std::ranges::replace(name, ' ', '_');
    return name;
}

// Only the properties the schemas mark are read, since other arrays of strings
// in a record are not sensor names.
std::vector<std::string> referencesOf(
    const EMConfig& config, const schema_dbus_types::SchemaDBusTypes& schemas)
{
    std::vector<std::string> references;
    for (const nlohmann::json::object_t& record : config.exposesRecords)
    {
        const nlohmann::json* type = findValue(record, "Type");
        if (type == nullptr || !type->is_string())
        {
            continue;
        }
        const std::string interface =
            schema_dbus_types::recordInterface(type->get<std::string>());
        for (const auto& [property, value] : record)
        {
            if (!value.is_array() ||
                !schemas.refersToSensors(interface, property))
            {
                continue;
            }
            for (const nlohmann::json& element : value)
            {
                if (element.is_string())
                {
                    references.push_back(element.get<std::string>());
                }
            }
        }
    }
    return references;
}

// pid-control reads a reference that is not a valid object path segment as a
// regular expression that must match the end of the sensor's path.
bool matchesOnlyAfterRename(const std::string& reference,
                            const std::string& oldName,
                            const std::string& newName)
{
    if (std::ranges::all_of(reference, [](unsigned char c) {
            return std::isalnum(c) != 0 || c == '_';
        }))
    {
        return false;
    }
    try
    {
        const std::regex pattern("/" + reference + "$");
        return std::regex_search("/" + normalized(newName), pattern) &&
               !std::regex_search("/" + normalized(oldName), pattern);
    }
    catch (const std::regex_error&)
    {
        return false;
    }
}

// A sensor is referred to by its name, so renaming it breaks what refers to
// the old name. The board's own references and a name another record already
// has stop the rename, and so does a reference that is read as a regular
// expression and would start to match the sensor. A reference in another
// configuration to the old name is only logged, and the rename still applies.
// @returns whether the rename of a sensor from oldName to newName must not be
//          applied
bool renameBlocked(const std::string& oldName, const std::string& newName,
                   const EMConfig& own, const nlohmann::json::object_t& record,
                   const SystemConfiguration& all,
                   const schema_dbus_types::SchemaDBusTypes& schemas)
{
    for (const std::string& reference : referencesOf(own, schemas))
    {
        if (reference == oldName || reference.starts_with(oldName + " "))
        {
            lg2::error("Not renaming {OLD} of {BOARD} to {NEW}, the board "
                       "refers to it as {REFERENCE}",
                       "OLD", oldName, "BOARD", own.name, "NEW", newName,
                       "REFERENCE", reference);
            return true;
        }
    }

    bool blocked = false;
    for (const auto& [key, config] : all)
    {
        for (const nlohmann::json::object_t& other : config.exposesRecords)
        {
            if (&other == &record)
            {
                continue;
            }
            for (const auto& [property, value] : other)
            {
                if (isNameKey(property) && value == newName)
                {
                    lg2::error(
                        "Not renaming {OLD} of {BOARD} to {NEW}, {OTHER} "
                        "has that name",
                        "OLD", oldName, "BOARD", own.name, "NEW", newName,
                        "OTHER", config.name);
                    blocked = true;
                }
            }
        }
        for (const std::string& reference : referencesOf(config, schemas))
        {
            if (matchesOnlyAfterRename(reference, oldName, newName))
            {
                lg2::error("Not renaming {OLD} of {BOARD} to {NEW}, {OTHER} "
                           "refers to {REFERENCE}, which matches the new name",
                           "OLD", oldName, "BOARD", own.name, "NEW", newName,
                           "OTHER", config.name, "REFERENCE", reference);
                blocked = true;
            }
            else if (&config != &own &&
                     normalized(reference) == normalized(oldName))
            {
                lg2::error("{OTHER} refers to {OLD}, which {BOARD} gets the "
                           "name {NEW} for, and is left as it is",
                           "OTHER", config.name, "OLD", oldName, "BOARD",
                           own.name, "NEW", newName);
            }
        }
    }
    return blocked;
}

// A rename is checked every scan, so a configuration that appears later or a
// platform that goes gives the same result as a boot with the same set.
void keepAllowedRenames(std::map<std::string, const nlohmann::json*>& wanted,
                        const nlohmann::json::object_t& record,
                        const EMConfig& own,
                        const std::map<std::string, EMOverriddenValue>* saved,
                        const SystemConfiguration& all,
                        const schema_dbus_types::SchemaDBusTypes& schemas)
{
    for (auto it = wanted.begin(); it != wanted.end();)
    {
        const nlohmann::json* current = findValue(record, it->first);
        // A rename is judged against the name before any Override set it, so
        // a name an Override already applied is not taken for the original: the
        // saved original, or the record's own on the first scan.
        std::optional<nlohmann::json> before;
        if (saved != nullptr && saved->contains(it->first))
        {
            before = saved->at(it->first).original;
        }
        else if (current != nullptr)
        {
            before = *current;
        }
        if (!isNameKey(it->first) || !before.has_value() ||
            !before->is_string() || !it->second->is_string() ||
            *before == *it->second ||
            !renameBlocked(before->get<std::string>(),
                           it->second->get<std::string>(), own, record, all,
                           schemas))
        {
            ++it;
            continue;
        }
        it = wanted.erase(it);
    }
}

// @param lastApplied the value written before, none the first time, since a
//        vendor value that differs from the platform value is not a runtime
//        edit
bool writeValue(nlohmann::json::object_t& record, const std::string& property,
                const nlohmann::json& value, const nlohmann::json* lastApplied)
{
    const nlohmann::json* current = findValue(record, property);
    // A value that is not the one written last was changed at runtime, and the
    // platform's new value replaces it.
    if (lastApplied != nullptr && current != nullptr &&
        *current != *lastApplied)
    {
        lg2::warning("Dropping the runtime value of {PROPERTY} of {NAME}",
                     "PROPERTY", property, "NAME", record.at("Name"));
    }
    const bool changed = current == nullptr || *current != value;
    record.insert_or_assign(property, value);
    return changed;
}

bool restoreValue(nlohmann::json::object_t& record, const std::string& property,
                  const EMOverriddenValue& saved)
{
    const nlohmann::json* current = findValue(record, property);
    if (current == nullptr)
    {
        if (saved.original.has_value())
        {
            record.insert_or_assign(property, *saved.original);
            return true;
        }
        return false;
    }
    // Taking the value back drops a runtime change just as writeValue does,
    // since the original is what the record's own configuration says.
    if (*current != saved.applied)
    {
        lg2::warning("Dropping the runtime value of {PROPERTY} of {NAME}",
                     "PROPERTY", property, "NAME", record.at("Name"));
    }
    if (saved.original.has_value())
    {
        const bool changed = *current != *saved.original;
        record.insert_or_assign(property, *saved.original);
        return changed;
    }
    record.erase(property);
    return true;
}

// @returns whether the record changed, which decides if its configuration is
//          published again
bool applyToRecord(EMConfig& config, nlohmann::json::object_t& record,
                   const std::vector<ActiveEntry>& entries,
                   const SystemConfiguration& all,
                   const schema_dbus_types::SchemaDBusTypes& schemas)
{
    std::optional<std::string> key = keyOf(record);
    if (!key.has_value())
    {
        return false;
    }
    auto wanted = wantedValues(entries, record, config.name);
    auto saved = config.overriddenValues.find(*key);
    keepAllowedRenames(
        wanted, record, config,
        saved == config.overriddenValues.end() ? nullptr : &saved->second, all,
        schemas);
    if (wanted.empty() && saved == config.overriddenValues.end())
    {
        return false;
    }
    if (saved == config.overriddenValues.end())
    {
        saved = config.overriddenValues.try_emplace(*key).first;
    }

    bool changed = false;
    for (const auto& [property, value] : wanted)
    {
        auto known = saved->second.find(property);
        if (known == saved->second.end())
        {
            EMOverriddenValue entry;
            if (const nlohmann::json* current = findValue(record, property))
            {
                entry.original = *current;
            }
            entry.applied = *value;
            changed |= writeValue(record, property, *value, nullptr);
            saved->second.emplace(property, std::move(entry));
        }
        else if (known->second.applied != *value)
        {
            changed |=
                writeValue(record, property, *value, &known->second.applied);
            known->second.applied = *value;
        }
    }
    for (auto it = saved->second.begin(); it != saved->second.end();)
    {
        if (wanted.contains(it->first))
        {
            ++it;
            continue;
        }
        changed |= restoreValue(record, it->first, it->second);
        it = saved->second.erase(it);
    }
    if (saved->second.empty())
    {
        config.overriddenValues.erase(saved);
    }
    return changed;
}

// Values saved for a record that is gone cannot be taken back.
void dropValuesOfGoneRecords(EMConfig& config)
{
    std::set<std::string> live;
    for (const nlohmann::json::object_t& record : config.exposesRecords)
    {
        if (std::optional<std::string> key = keyOf(record))
        {
            live.insert(*key);
        }
    }
    std::erase_if(config.overriddenValues, [&live](const auto& saved) {
        return !live.contains(saved.first);
    });
}

} // namespace

std::vector<std::string> apply(
    SystemConfiguration& systemConfiguration,
    const SystemConfiguration& oldConfiguration,
    const SystemConfiguration& lastConfig,
    const std::unordered_set<std::string>& cachedBaseline,
    const schema_dbus_types::SchemaDBusTypes& schemas)
{
    const std::vector<const EMConfig*> holders =
        activeHolders(systemConfiguration, lastConfig, cachedBaseline);
    const bool anySaved =
        std::ranges::any_of(systemConfiguration, [](const auto& config) {
            return !config.second.overriddenValues.empty();
        });
    if (holders.empty() && !anySaved)
    {
        return {};
    }
    const std::vector<ActiveEntry> entries =
        activeEntries(holders, systemConfiguration);

    std::vector<std::string> republish;
    for (auto&& [key, config] : systemConfiguration)
    {
        dropValuesOfGoneRecords(config);
        bool changed = false;
        for (nlohmann::json::object_t& record : config.exposesRecords)
        {
            changed |= applyToRecord(config, record, entries,
                                     systemConfiguration, schemas);
        }
        // A configuration that is new in this scan is published after this
        // anyway, so only one that is already published is published again.
        if (changed && oldConfiguration.contains(key))
        {
            republish.push_back(key);
        }
    }
    return republish;
}

} // namespace overrides
