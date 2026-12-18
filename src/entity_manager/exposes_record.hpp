#pragma once

#include "config_probe.hpp"

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <utility>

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

    nlohmann::json toJson() const
    {
        if (deleted())
        {
            return nullptr;
        }
        nlohmann::json out = json;
        if (probe && !probe->probeStmt.empty())
        {
            out["Probe"] = probe->toJson();
        }
        return out;
    }

    nlohmann::json::object_t json;
    // Only platform records have a Probe. Keep it out of the properties
    // that undergo template substitution and are published on D-Bus.
    std::optional<ConfigProbe> probe;

    // State of the live record, never serialized. An unset result means
    // the record still needs its first evaluation.
    std::optional<bool> passed;
    bool published = false;
    bool boardFound = false;
};
