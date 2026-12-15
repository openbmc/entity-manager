#pragma once

#include "entity_manager/exposes_record.hpp"

#include <nlohmann/json.hpp>

#include <vector>

inline std::vector<ExposesRecord> toRecords(
    const std::vector<nlohmann::json::object_t>& records)
{
    std::vector<ExposesRecord> out;
    out.reserve(records.size());
    for (const nlohmann::json::object_t& record : records)
    {
        out.emplace_back(record);
    }
    return out;
}
