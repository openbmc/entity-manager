#include "record_probe.hpp"

#include "perform_probe.hpp"
#include "perform_scan.hpp"
#include "probe_parser.hpp"

#include <optional>

namespace record_probe
{

Context makeContext(const MapperGetSubTreeResponse& dbusProbeObjects,
                    const nlohmann::json& systemConfiguration)
{
    Context context{.dbusProbeObjects = dbusProbeObjects, .foundNames = {}};
    for (const auto& config : systemConfiguration)
    {
        context.foundNames.emplace_back(config.at("Name").get<std::string>());
    }
    return context;
}

static std::optional<std::vector<std::string>> probeStatements(
    const nlohmann::json& probe)
{
    if (const auto* statement = probe.get_ptr<const std::string*>())
    {
        return std::vector<std::string>{*statement};
    }
    const auto* array = probe.get_ptr<const nlohmann::json::array_t*>();
    if (array == nullptr)
    {
        return std::nullopt;
    }
    std::vector<std::string> statements;
    for (const auto& element : *array)
    {
        const auto* statement = element.get_ptr<const std::string*>();
        if (statement == nullptr)
        {
            return std::nullopt;
        }
        statements.emplace_back(*statement);
    }
    return statements;
}

bool recordPasses(const nlohmann::json::object_t& record,
                  const Context& context)
{
    auto probe = record.find("Probe");
    if (probe == record.end())
    {
        return false;
    }
    // EMConfig rejects a configuration whose record Probe does not parse.
    std::optional<std::vector<std::string>> statements =
        probeStatements(probe->second);
    if (!statements)
    {
        return false;
    }
    std::optional<probe::ParsedProbe> parsed =
        probe::parseProbeCommand(*statements);
    if (!parsed)
    {
        return false;
    }
    scan::FoundDevices devices;
    return probe::detail::doProbe(parsed->ast, context.dbusProbeObjects,
                                  context.foundNames, devices);
}

Change recordChange(const nlohmann::json::object_t& record,
                    const Context& before, const Context& after)
{
    const bool wasPublished = recordPasses(record, before);
    const bool isPublished = recordPasses(record, after);
    if (wasPublished == isPublished)
    {
        return Change::none;
    }
    return isPublished ? Change::publish : Change::withdraw;
}

} // namespace record_probe
