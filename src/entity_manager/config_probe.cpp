#include "config_probe.hpp"

#include "probe_parser.hpp"

#include <nlohmann/json.hpp>

#include <memory>
#include <optional>
#include <string>
#include <utility>

std::optional<ConfigProbe> ConfigProbe::fromJson(const nlohmann::json& value)
{
    ConfigProbe result;
    result.isArrayProbeStmt = value.is_array();
    if (const auto* array = value.get_ptr<const nlohmann::json::array_t*>())
    {
        for (const auto& item : *array)
        {
            const auto* statement = item.get_ptr<const std::string*>();
            if (statement == nullptr)
            {
                return std::nullopt;
            }
            result.probeStmt.push_back(*statement);
        }
    }
    else if (const auto* statement = value.get_ptr<const std::string*>())
    {
        result.probeStmt.push_back(*statement);
    }
    else
    {
        return std::nullopt;
    }

    auto parsed = probe::parseProbeCommand(result.probeStmt);
    if (!parsed)
    {
        return std::nullopt;
    }
    result.probeTokens = std::move(parsed->tokens);
    result.probeAst =
        std::make_shared<const probe::Ast>(std::move(parsed->ast));
    return result;
}

nlohmann::json ConfigProbe::toJson() const
{
    // Preserve the distinction between a string and a single-element array.
    if (!isArrayProbeStmt && probeStmt.size() == 1)
    {
        return probeStmt.front();
    }
    return probeStmt;
}
