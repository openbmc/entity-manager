#pragma once

#include <nlohmann/json.hpp>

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

    nlohmann::json::object_t json;
};
