#pragma once

#include "probe_lexer.hpp"
#include "probe_parser.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <flat_map>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// A record of the Overrides array of a platform configuration. Bus and Address
// are numbers whichever way the file wrote them, so they compare with the
// expanded record they select.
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
    std::vector<nlohmann::json::object_t> exposesRecords;

    // fromJson rejects a configuration whose Overrides are malformed or that
    // is not a Platform configuration, so every entry is usable by apply.
    // They are not published.
    std::vector<EMOverride> overrides;

    // The values that Overrides of other configurations replaced in records
    // of this one, by overriddenKey and property. They stay outside the
    // Exposes records, which are published with every key, and are not
    // published. A record is found by what Overrides select it by, since its
    // position in exposesRecords changes when a cache is loaded and when
    // AddObject fills a deleted slot.
    std::map<std::string, std::map<std::string, EMOverriddenValue>>
        overriddenValues;

    // map of extra interfaces starting with 'xyz.openbmc_project....'
    std::flat_map<std::string, nlohmann::json::object_t> extraInterfaces;

  private:
    // @throws exception on error, prefer 'fromJson' function
    explicit EMConfig(const nlohmann::json::object_t& config, bool fromCache);
};
