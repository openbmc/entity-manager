#pragma once

#include "probe_lexer.hpp"
#include "probe_parser.hpp"

#include <nlohmann/json.hpp>

#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace exposes_record
{

inline const std::string* stringField(const nlohmann::json::object_t& json,
                                      const std::string& key)
{
    auto it = json.find(key);
    if (it == json.end())
    {
        return nullptr;
    }
    return it->second.get_ptr<const std::string*>();
}

} // namespace exposes_record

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

    // An empty record marks a deleted slot.
    bool deleted() const
    {
        return json.empty();
    }

    // @returns the record's Name or Type, or nullptr if it has none
    const std::string* name() const
    {
        return exposes_record::stringField(json, "Name");
    }
    const std::string* type() const
    {
        return exposes_record::stringField(json, "Type");
    }

    nlohmann::json::object_t json;
    // Set for each record of a platform configuration.
    std::optional<RecordProbe> probe;
};
