#pragma once

#include "exposes_record.hpp"
#include "probe_lexer.hpp"
#include "probe_parser.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <flat_map>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

struct ExtraObject
{
    // Unnamed: the configuration's own interfaces, published on the
    // configuration object path. Named: an Extra array entry, published on
    // a child object path.
    std::optional<std::string> name;
    // Interfaces carried by this object, keyed by interface name. A named
    // record is a child D-Bus object that can carry multiple interfaces;
    // its interface names are validated when parsing.
    std::flat_map<std::string, nlohmann::json::object_t> interfaces;

    bool isChildObject() const
    {
        return name.has_value();
    }
};

// Compare Bus and Address as numbers because template expansion can change
// the representation of the selected record.
struct EMOverride
{
    std::string name;
    std::string targetType;
    uint64_t bus = 0;
    uint64_t address = 0;
    nlohmann::json::object_t properties;

    bool operator==(const EMOverride&) const = default;
};

// Kept so a property can go back to what it was when no Overrides state it any
// more, and so a changed platform value can be told from a runtime edit.
// Without an original the property was added, so taking the value back removes
// it.
struct EMOverriddenValue
{
    std::optional<nlohmann::json> original;
    nlohmann::json applied;
};

class EMConfig
{
  public:
    explicit EMConfig() = default;

    // The values an Overrides record replaced are kept in the cache and are
    // not valid in a configuration file, so only the caller that reads the
    // cache says so.
    static std::optional<EMConfig> fromJson(const nlohmann::json& config,
                                            bool fromCache = false);

    static std::string overriddenKey(const std::string& type, uint64_t bus,
                                     uint64_t address);

    nlohmann::json toJson() const;
    nlohmann::json::object_t toJsonObject() const;

    std::string name;
    std::string type;

    bool isArrayProbeStmt = true;
    std::vector<std::string> probeStmt;
    // The tokens of probeStmt, set by fromJson, which rejects a configuration
    // whose Probe does not parse. The D-Bus interfaces to probe are read from
    // them.
    std::vector<probe::Token> probeTokens;
    // The tree of probeStmt, set by fromJson with the tokens and evaluated by
    // doProbe. The copies of this record that the scan makes share it.
    std::shared_ptr<const probe::Ast> probeAst;

    // Empty objects mark deleted slots and serialize as null. Keep their
    // indices stable until cached configurations are restored.
    std::vector<ExposesRecord> exposesRecords;

    // Keep platform instructions out of Exposes so they are not published
    // as device properties.
    std::vector<EMOverride> overrides;

    // The values that Overrides of other configurations replaced in records
    // of this one, by overriddenKey and property. They stay outside the
    // Exposes records, which are published with every key, and are not
    // published. A record is found by what Overrides select it by, since its
    // position in exposesRecords changes when a cache is loaded and when
    // AddObject fills a deleted slot.
    std::map<std::string, std::map<std::string, EMOverriddenValue>>
        overriddenValues;

    // The positions of the records that AddObject added since the daemon
    // started. Such a record can be written and deleted until a restart, and
    // publishing its configuration again must not end that earlier. Not saved:
    // a record from the cache is published like one from a file.
    std::set<size_t> addedAtRuntime;

    // An empty array has no element to infer a D-Bus type from. Keep a
    // reference list that a client cleared writable across publication,
    // without exposing empty arrays that the file supplied.
    std::set<std::pair<size_t, std::string>> clearedReferences;

    // Interfaces published below the configuration object. Named entries from
    // the Extra array let a board expose multiple instances of an interface
    // such as xyz.openbmc_project.Inventory.Item.NetworkInterface.
    std::vector<ExtraObject> extraObjects;

  private:
    // @throws exception on error, prefer 'fromJson' function
    explicit EMConfig(const nlohmann::json::object_t& config, bool fromCache);
};
