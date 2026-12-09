#pragma once

#include "exposes_record.hpp"
#include "probe_lexer.hpp"
#include "probe_parser.hpp"

#include <nlohmann/json.hpp>

#include <flat_map>
#include <memory>
#include <optional>
#include <string>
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

class EMConfig
{
  public:
    explicit EMConfig() = default;

    static std::optional<EMConfig> fromJson(const nlohmann::json& config);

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

    // Interfaces published below the configuration object. Named entries from
    // the Extra array let a board expose multiple instances of an interface
    // such as xyz.openbmc_project.Inventory.Item.NetworkInterface.
    std::vector<ExtraObject> extraObjects;

  private:
    // @throws exception on error, prefer 'fromJson' function
    explicit EMConfig(const nlohmann::json::object_t& config);
};
