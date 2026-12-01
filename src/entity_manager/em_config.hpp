#pragma once

#include "probe_lexer.hpp"
#include "probe_parser.hpp"

#include <nlohmann/json.hpp>

#include <flat_map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

// The Probe of a platform configuration's record, which fromJson takes out of
// the record so that it is neither templated nor published with it.
struct RecordProbe
{
    bool isArrayProbeStmt = true;
    // Empty for a record without a Probe, which always passes.
    std::vector<std::string> probeStmt;
    std::vector<probe::Token> probeTokens;
    std::shared_ptr<const probe::Ast> probeAst;
    // Whether the Probe passed when last evaluated for the live configuration,
    // unset before that.
    std::optional<bool> passed;
    bool published = false;
    // Whether the board the record names was found when last evaluated.
    bool boardFound = false;
};

struct ExposesRecord
{
    explicit ExposesRecord(nlohmann::json::object_t json = {}) :
        json(std::move(json))
    {}

    nlohmann::json::object_t json;
    // Set for each record of a platform configuration.
    std::optional<RecordProbe> probe;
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
    // fromJson rejects a platform record whose Probe does not parse, and
    // records of a platform that share a Name.
    std::vector<ExposesRecord> exposesRecords;

    // map of extra interfaces starting with 'xyz.openbmc_project....'
    std::flat_map<std::string, nlohmann::json::object_t> extraInterfaces;

  private:
    // @throws exception on error, prefer 'fromJson' function
    explicit EMConfig(const nlohmann::json::object_t& config);

    // @throws std::invalid_argument if records share a Name
    void checkRecordNames() const;
    bool parseRecordProbes();
};
