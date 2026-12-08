#include "overrides.hpp"

#include "../dbus_util.hpp"
#include "utils.hpp"

#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <utility>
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

// A record without a Name is not published, but it is in its configuration
// and can be selected, so what is logged about a record cannot rely on one.
std::string shownName(const nlohmann::json::object_t& record)
{
    const nlohmann::json* name = findValue(record, "Name");
    return name != nullptr && name->is_string() ? name->get<std::string>()
                                                : "(no Name)";
}

// An expanded record holds a number that a template computed as signed or
// unsigned, one set at runtime holds it as a double, and one added at runtime
// may hold it as text, so all of them compare as the number.
std::optional<uint64_t> asUnsigned(const nlohmann::json* value)
{
    if (value == nullptr)
    {
        return std::nullopt;
    }
    if (const std::string* text = value->get_ptr<const std::string*>())
    {
        return em_utils::parseAsNumber(*text);
    }
    if (!value->is_number())
    {
        return std::nullopt;
    }
    if (value->is_number_float())
    {
        const double number = value->get<double>();
        // 2^53: every whole number below it is exact in a double.
        return number < 0 || number > 9007199254740992.0 ||
                       number != std::floor(number)
                   ? std::nullopt
                   : std::optional<uint64_t>(static_cast<uint64_t>(number));
    }
    const int64_t number = value->get<int64_t>();
    return number < 0 ? std::nullopt
                      : std::optional<uint64_t>(static_cast<uint64_t>(number));
}

// A record is picked by its type, bus and address, whichever name the vendor
// gave it, since a vendor file may rename its records.
bool selects(const EMOverride& entry, const nlohmann::json::object_t& record)
{
    const nlohmann::json* type = findValue(record, "Type");
    return type != nullptr && *type == entry.targetType &&
           asUnsigned(findValue(record, "Bus")) == entry.bus &&
           asUnsigned(findValue(record, "Address")) == entry.address;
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

// A cached platform still counts until it is reported removed, so an early
// scan does not undo its values. The pointers avoid copying the records and
// remain valid only while the flat_maps keep their keys.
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
        if (config.overrides.empty() || systemConfiguration.contains(key) ||
            !cachedBaseline.contains(key))
        {
            continue;
        }
        // The key follows what the Probe matched, so the platform can be found
        // again under another one. That is the cached configuration itself:
        // counted as a second one, each of its properties would be stated by
        // two Overrides and so not applied.
        const bool foundAgain = std::ranges::any_of(
            systemConfiguration, [&config](const auto& found) {
                return found.second.name == config.name &&
                       found.second.type == config.type;
            });
        if (!foundAgain)
        {
            holders.push_back(&config);
        }
    }
    return holders;
}

std::vector<ActiveEntry> activeEntries(
    const std::vector<const EMConfig*>& holders,
    const SystemConfiguration& systemConfiguration)
{
    std::vector<ActiveEntry> entries;
    for (const EMConfig* holder : holders)
    {
        for (const EMOverride& entry : holder->overrides)
        {
            // Which of several records the entry means cannot be told, and
            // applying it to all of them would give each the values of one.
            size_t selected = 0;
            for (const auto& [key, config] : systemConfiguration)
            {
                selected += std::ranges::count_if(
                    config.exposesRecords,
                    [&entry](const ExposesRecord& record) {
                        return selects(entry, record.json);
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
        for (uint64_t k = 0; k < index; ++k)
        {
            if (!hasKey(record, k == 0 ? "Name" : "Name" + std::to_string(k)))
            {
                return false;
            }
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
                           "PROPERTY", property, "NAME", shownName(record),
                           "BOARD", board);
                wanted.erase(property);
                overlapping.insert(property);
                continue;
            }
            wanted.emplace(property, &value);
        }
    }
    return wanted;
}

// Every record gets a plan before a value is written, so a name and Thresholds
// are judged against what the call leaves in all the records, and the result
// does not depend on the order the configurations are stored in. The references
// hold on the same terms as the pointers of activeHolders.
struct Plan
{
    const std::string& boardKey;
    EMConfig& config;
    nlohmann::json::object_t& record;
    // None for a record that Overrides cannot select.
    std::optional<std::string> recordKey;
    std::map<std::string, const nlohmann::json*> wanted;
};

const std::map<std::string, EMOverriddenValue>* savedOf(const Plan& plan)
{
    if (!plan.recordKey.has_value())
    {
        return nullptr;
    }
    auto saved = plan.config.overriddenValues.find(*plan.recordKey);
    return saved == plan.config.overriddenValues.end()
               ? nullptr
               : &saved->second;
}

// A value that no Override states any more goes back to the one saved for it.
// A stated value is written unless it is the one written last time: then
// whatever the record holds stays, which may be a value changed at runtime,
// since the platform has said nothing new.
nlohmann::json::object_t resultOf(const Plan& plan)
{
    nlohmann::json::object_t result = plan.record;
    const std::map<std::string, EMOverriddenValue>* saved = savedOf(plan);
    if (saved != nullptr)
    {
        for (const auto& [property, value] : *saved)
        {
            if (plan.wanted.contains(property))
            {
                continue;
            }
            if (value.original.has_value())
            {
                result.insert_or_assign(property, *value.original);
            }
            else
            {
                result.erase(property);
            }
        }
    }
    for (const auto& [property, value] : plan.wanted)
    {
        if (saved != nullptr)
        {
            auto known = saved->find(property);
            if (known != saved->end() && known->second.applied == *value)
            {
                continue;
            }
        }
        result.insert_or_assign(property, *value);
    }
    return result;
}

bool isNameKey(std::string_view property)
{
    if (!property.starts_with("Name"))
    {
        return false;
    }
    property.remove_prefix(4);
    return std::ranges::all_of(property, [](unsigned char c) {
        return std::isdigit(c) != 0;
    });
}

// dbus-sensors publishes a sensor with the spaces of its name as underscores
// and pid-control looks a reference up the same way, so names that differ only
// in that are one sensor, to a reference and to another record alike.
std::string normalized(std::string name)
{
    std::ranges::replace(name, ' ', '_');
    return name;
}

// What a record states to refer to a sensor, kept as written for the log,
// since it is the text the integrator looks for.
struct Reference
{
    const EMConfig& owner;
    std::string written;
    // None when the reference is not a name, see nameIn.
    std::optional<std::string> name;
};

// A path suffix identifies a sensor by its last component. An empty
// reference or an expression gives us no such name, and pid-control can
// match an expression against paths that entity-manager does not know.
std::optional<std::string> nameIn(const std::string& text)
{
    const auto valid = [](unsigned char c) {
        return std::isalnum(c) != 0 || c == '_' || c == '/';
    };
    if (text.empty() || text.front() == '/' || text.back() == '/' ||
        text.contains("//") || !std::ranges::all_of(text, valid))
    {
        return std::nullopt;
    }
    const size_t slash = text.rfind('/');
    return slash == std::string::npos ? text : text.substr(slash + 1);
}

// Only the properties the schemas mark are read, since other arrays of strings
// in a record are not sensor names.
std::vector<Reference> referencesOf(
    const SystemConfiguration& all,
    const schema_dbus_types::SchemaDBusTypes& schemas)
{
    std::vector<Reference> references;
    for (const auto& [key, config] : all)
    {
        for (const ExposesRecord& exposed : config.exposesRecords)
        {
            const auto& record = exposed.json;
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
                    if (!element.is_string())
                    {
                        continue;
                    }
                    std::string text = element.get<std::string>();
                    std::optional<std::string> name = nameIn(normalized(text));
                    references.push_back(
                        {config, std::move(text), std::move(name)});
                }
            }
        }
    }
    return references;
}

// A daemon also names sensors after the name of the record and a label, such
// as "<name> temp1", so a reference to one of those is one to the record,
// unless a longer name of a record fits it: next to a record "CPU", a
// reference "CPU Temp Margin" is one to the record "CPU Temp".
bool refersTo(const std::string& name, const std::string& sensor,
              const std::set<std::string>& allNames)
{
    if (name == sensor)
    {
        return true;
    }
    return name.starts_with(sensor + "_") &&
           std::ranges::none_of(allNames, [&](const std::string& other) {
               return other.size() > sensor.size() &&
                      (name == other || name.starts_with(other + "_"));
           });
}

struct Rename
{
    Plan& plan;
    std::string property;
    // Empty when the Override adds the name, which then has no reference to
    // leave behind.
    std::string oldName;
    std::string newName;
    bool applies = true;
};

// A name is judged against the one the record had before any Override set it,
// so a name an Override already applied is not taken for the original: the
// saved one, or the record's own the first time.
std::vector<Rename> renamesOf(std::vector<Plan>& plans)
{
    std::vector<Rename> renames;
    for (Plan& plan : plans)
    {
        const std::map<std::string, EMOverriddenValue>* saved = savedOf(plan);
        for (const auto& [property, value] : plan.wanted)
        {
            if (!isNameKey(property) || !value->is_string())
            {
                continue;
            }
            const nlohmann::json* before = findValue(plan.record, property);
            if (saved != nullptr)
            {
                auto known = saved->find(property);
                if (known != saved->end())
                {
                    before = known->second.original.has_value()
                                 ? &*known->second.original
                                 : nullptr;
                }
            }
            if (before != nullptr &&
                (!before->is_string() || *before == *value))
            {
                continue;
            }
            renames.push_back(
                {plan, property,
                 before == nullptr ? std::string() : before->get<std::string>(),
                 value->get<std::string>()});
        }
    }
    return renames;
}

bool blockedByReferences(const Rename& rename,
                         const std::vector<Reference>& references,
                         const std::set<std::string>& allNames)
{
    const std::string oldSensor = normalized(rename.oldName);
    const std::string newSensor = normalized(rename.newName);
    const EMConfig& board = rename.plan.config;

    bool blocked = false;
    for (const Reference& reference : references)
    {
        // Whichever configuration it is in: the expression may mean the old
        // name, or take the new one in with the sensors it was written for.
        if (!reference.name.has_value())
        {
            lg2::error("Not setting {PROPERTY} of {NAME} of {BOARD} to {NEW}, "
                       "{OTHER} refers to sensors as {REFERENCE}, which is "
                       "not a name",
                       "PROPERTY", rename.property, "NAME",
                       shownName(rename.plan.record), "BOARD", board.name,
                       "NEW", rename.newName, "OTHER", reference.owner.name,
                       "REFERENCE", reference.written);
            blocked = true;
            continue;
        }
        if (!oldSensor.empty() &&
            refersTo(*reference.name, oldSensor, allNames) &&
            !refersTo(*reference.name, newSensor, allNames))
        {
            if (&reference.owner != &board)
            {
                lg2::error("{OTHER} refers to {OLD} as {REFERENCE}, which "
                           "{BOARD} gets the name {NEW} for, and is left as "
                           "it is",
                           "OTHER", reference.owner.name, "OLD", rename.oldName,
                           "REFERENCE", reference.written, "BOARD", board.name,
                           "NEW", rename.newName);
                continue;
            }
            lg2::error("Not setting {PROPERTY} of {NAME} of {BOARD} to {NEW}, "
                       "the board refers to the old name as {REFERENCE}",
                       "PROPERTY", rename.property, "NAME",
                       shownName(rename.plan.record), "BOARD", board.name,
                       "NEW", rename.newName, "REFERENCE", reference.written);
            blocked = true;
        }
    }
    return blocked;
}

using RecordsByName =
    std::map<std::string, std::vector<const nlohmann::json::object_t*>>;

// Compare D-Bus path segments because punctuation can make different names
// collide on the same board.
using PublishedRecords =
    std::map<std::tuple<std::string, std::string, std::string>, size_t>;

PublishedRecords::key_type publishedKey(const Plan& plan,
                                        const std::string& name)
{
    const auto* type = findValue(plan.record, "Type");
    return {plan.boardKey,
            type != nullptr && type->is_string() ? type->get<std::string>()
                                                 : std::string{},
            dbus_util::sanitizeForDBusPathSegment(name)};
}

// Names are looked up as the plans leave them and not as the records are now,
// so a name that one record gives up is free for another.
RecordsByName recordsByName(const std::vector<Plan>& plans,
                            PublishedRecords* published = nullptr)
{
    RecordsByName byName;
    for (const Plan& plan : plans)
    {
        const auto add = [&byName, published,
                          &plan](const nlohmann::json::object_t& result) {
            for (const auto& [property, value] : result)
            {
                if (isNameKey(property) && value.is_string())
                {
                    const auto& name = value.get_ref<const std::string&>();
                    byName[normalized(name)].push_back(&plan.record);
                    if (published != nullptr && property == "Name")
                    {
                        ++(*published)[publishedKey(plan, name)];
                    }
                }
            }
        };
        if (plan.wanted.empty() && savedOf(plan) == nullptr)
        {
            add(plan.record);
        }
        else
        {
            add(resultOf(plan));
        }
    }
    return byName;
}

// Several names of one record may be the same, as the configuration of a
// device with one channel writes them, so only another record takes a name.
bool takenByAnother(const RecordsByName& byName, const Rename& rename)
{
    auto found = byName.find(normalized(rename.newName));
    return found != byName.end() &&
           std::ranges::any_of(
               found->second,
               [&rename](const nlohmann::json::object_t* record) {
                   return record != &rename.plan.record;
               });
}

// A board must keep the sensors its own records refer to. A reference in
// another configuration is reported so its owner can update it.
// Decide all renames together before writing any of them, since a swap
// would look like a collision if one record were renamed first.
void keepAllowedRenames(std::vector<Plan>& plans,
                        const SystemConfiguration& all,
                        const schema_dbus_types::SchemaDBusTypes& schemas)
{
    std::vector<Rename> renames = renamesOf(plans);
    if (renames.empty())
    {
        return;
    }

    const std::vector<Reference> references = referencesOf(all, schemas);
    std::set<std::string> allNames;
    for (const auto& [name, records] : recordsByName(plans))
    {
        allNames.insert(name);
    }
    for (const Rename& rename : renames)
    {
        allNames.insert(normalized(rename.oldName));
    }
    for (Rename& rename : renames)
    {
        if (blockedByReferences(rename, references, allNames))
        {
            rename.plan.wanted.erase(rename.property);
            rename.applies = false;
        }
    }

    // A name that is not applied leaves its record with the old one, which
    // another record may have been about to get, so this repeats until no
    // further name is taken. A round judges every name against one result, so
    // two records that are to get the same name both keep theirs.
    for (bool anyTaken = true; anyTaken;)
    {
        PublishedRecords published;
        const RecordsByName byName = recordsByName(plans, &published);
        anyTaken = false;
        for (Rename& rename : renames)
        {
            if (!rename.applies)
            {
                continue;
            }
            bool duplicatePath = false;
            if (rename.property == "Name")
            {
                const auto key = publishedKey(rename.plan, rename.newName);
                auto path = published.find(key);
                duplicatePath =
                    (path != published.end() && path->second > 1) ||
                    std::ranges::any_of(
                        rename.plan.config.extraObjects,
                        [&key](const ExtraObject& extra) {
                            return extra.name &&
                                   dbus_util::sanitizeForDBusPathSegment(
                                       *extra.name) == std::get<2>(key);
                        });
            }
            if (!duplicatePath && !takenByAnother(byName, rename))
            {
                continue;
            }
            lg2::error("Not setting {PROPERTY} of {NAME} of {BOARD} to {NEW}, "
                       "another record has that name",
                       "PROPERTY", rename.property, "NAME",
                       shownName(rename.plan.record), "BOARD",
                       rename.plan.config.name, "NEW", rename.newName);
            rename.plan.wanted.erase(rename.property);
            rename.applies = false;
            anyTaken = true;
        }
    }
}

// Thresholds are judged against the record as the call leaves it, so the ones
// for a sensor that the same Overrides name fit in the call that names it, and
// the ones for a sensor whose name is not applied or is taken back do not.
void dropThresholdsThatDoNotFit(Plan& plan)
{
    auto thresholds = plan.wanted.find("Thresholds");
    if (thresholds == plan.wanted.end() ||
        thresholdsFit(resultOf(plan), *thresholds->second))
    {
        return;
    }
    lg2::error("The Thresholds of an Override do not fit the sensors of "
               "{NAME} of {BOARD}, applying none of them",
               "NAME", shownName(plan.record), "BOARD", plan.config.name);
    plan.wanted.erase(thresholds);
}

// @returns whether the record changed, which decides if its configuration is
//          published again
bool carryOut(Plan& plan)
{
    if (!plan.recordKey.has_value())
    {
        return false;
    }
    auto& allSaved = plan.config.overriddenValues;
    auto saved = allSaved.find(*plan.recordKey);
    if (plan.wanted.empty() && saved == allSaved.end())
    {
        return false;
    }
    // Worked out first, since it reads what is saved, which the loops below
    // bring up to date.
    nlohmann::json::object_t result = resultOf(plan);
    if (saved == allSaved.end())
    {
        saved = allSaved.try_emplace(*plan.recordKey).first;
    }

    // A value that is not the one written last was changed at runtime, and
    // the platform's new value or the record's own replaces it.
    const auto warnIfChangedAtRuntime = [&plan](
                                            const std::string& property,
                                            const nlohmann::json& lastApplied) {
        const nlohmann::json* current = findValue(plan.record, property);
        if (current != nullptr && *current != lastApplied)
        {
            lg2::warning("Dropping the runtime value of {PROPERTY} of {NAME}",
                         "PROPERTY", property, "NAME", shownName(plan.record));
        }
    };

    for (const auto& [property, value] : plan.wanted)
    {
        auto known = saved->second.find(property);
        if (known == saved->second.end())
        {
            // Nothing was written before, so a value of the record that
            // differs from the platform's is its own and not a runtime edit.
            EMOverriddenValue entry;
            if (const nlohmann::json* current =
                    findValue(plan.record, property))
            {
                entry.original = *current;
            }
            entry.applied = *value;
            saved->second.emplace(property, std::move(entry));
        }
        else if (known->second.applied != *value)
        {
            warnIfChangedAtRuntime(property, known->second.applied);
            known->second.applied = *value;
        }
    }
    for (auto it = saved->second.begin(); it != saved->second.end();)
    {
        if (plan.wanted.contains(it->first))
        {
            ++it;
            continue;
        }
        warnIfChangedAtRuntime(it->first, it->second.applied);
        it = saved->second.erase(it);
    }
    if (saved->second.empty())
    {
        allSaved.erase(saved);
    }

    const bool changed = result != plan.record;
    plan.record = std::move(result);
    return changed;
}

// Values saved for a record that is gone cannot be taken back.
void dropValuesOfGoneRecords(EMConfig& config)
{
    std::set<std::string> live;
    for (const ExposesRecord& record : config.exposesRecords)
    {
        if (std::optional<std::string> key = keyOf(record.json))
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
    const schema_dbus_types::SchemaDBusTypes& schemas,
    const nlohmann::json::object_t* added)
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

    std::vector<Plan> plans;
    for (auto&& [key, config] : systemConfiguration)
    {
        dropValuesOfGoneRecords(config);
        for (ExposesRecord& exposed : config.exposesRecords)
        {
            auto& record = exposed.json;
            std::optional<std::string> recordKey = keyOf(record);
            // What is saved under the key of a record that was just added or
            // selected anew was written to another record with that key,
            // which the Overrides no longer select now that there are two,
            // so it is taken back from that one and this one is left alone.
            if (recordKey.has_value() && &record == added &&
                config.overriddenValues.contains(*recordKey))
            {
                recordKey.reset();
            }
            std::map<std::string, const nlohmann::json*> wanted;
            if (recordKey.has_value())
            {
                wanted = wantedValues(entries, record, config.name);
            }
            plans.push_back(
                {key, config, record, std::move(recordKey), std::move(wanted)});
        }
    }
    keepAllowedRenames(plans, systemConfiguration, schemas);

    std::set<std::string> republish;
    for (Plan& plan : plans)
    {
        dropThresholdsThatDoNotFit(plan);
        if (carryOut(plan) && oldConfiguration.contains(plan.boardKey))
        {
            republish.insert(plan.boardKey);
        }
    }
    return {republish.begin(), republish.end()};
}

bool sameSelectorValue(std::string_view name, const nlohmann::json& current,
                       const nlohmann::json& next)
{
    if (name == "Type")
    {
        return current == next;
    }
    return asUnsigned(&current) == asUnsigned(&next);
}

bool takeBack(EMConfig& config, nlohmann::json::object_t& record)
{
    Plan plan{config.name, config, record, keyOf(record), {}};
    return carryOut(plan);
}

bool platformRemoved(const std::string& name, const EMConfig& platform,
                     const SystemConfiguration& systemConfiguration,
                     const std::unordered_set<std::string>& cachedBaseline)
{
    return !platform.overrides.empty() && !systemConfiguration.contains(name) &&
           cachedBaseline.contains(name);
}

} // namespace overrides
