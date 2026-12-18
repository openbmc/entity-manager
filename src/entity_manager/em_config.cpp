
#include "em_config.hpp"

#include "config_probe.hpp"

#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>

#include <expected>
#include <utility>

// @returns error message on failure
template <typename T>
std::expected<void, std::string> getConfigProp(
    const nlohmann::json::object_t& config, const std::string& name,
    T& property)
{
    auto nameIt = config.find(name);

    if (nameIt == config.end())
    {
        return std::unexpected(std::format("property '{}' not found", name));
    }

    const T* ptr = nameIt->second.get_ptr<const T*>();

    if (ptr == nullptr)
    {
        return std::unexpected(
            std::format("property '{}' has wrong type", name));
    }

    property = *ptr;

    return std::expected<void, std::string>(std::in_place_t{});
}

std::optional<EMConfig> EMConfig::fromJson(const nlohmann::json& config)
{
    const nlohmann::json::object_t* obj =
        config.get_ptr<const nlohmann::json::object_t*>();

    if (obj == nullptr)
    {
        lg2::error("config was not an object");
        return std::nullopt;
    }

    try
    {
        return EMConfig(*obj);
    }
    catch (const std::exception& except)
    {
        lg2::error("{MSG}", "MSG", except);
    }

    return std::nullopt;
}

static bool parseExposesRecord(std::vector<ExposesRecord>& exposesRecords,
                               const nlohmann::json::object_t* obj,
                               bool isPlatform)
{
    std::string value;

    auto result = getConfigProp<std::string>(*obj, "Name", value);
    if (!result.has_value())
    {
        lg2::error("Error: {ERROR}", "ERROR", result.error());
        return false;
    }
    result = getConfigProp<std::string>(*obj, "Type", value);
    if (!result.has_value())
    {
        lg2::error("Error: {ERROR}", "ERROR", result.error());
        return false;
    }

    if (!isPlatform)
    {
        exposesRecords.emplace_back(*obj);
        return true;
    }

    ExposesRecord record;
    for (const auto& [key, property] : *obj)
    {
        if (key == "Probe")
        {
            record.probe = ConfigProbe::fromJson(property);
            if (!record.probe)
            {
                lg2::error("Invalid Probe for platform record {NAME}", "NAME",
                           obj->at("Name").get_ref<const std::string&>());
                return false;
            }
        }
        else
        {
            record.json.emplace(key, property);
        }
    }
    if (!record.probe)
    {
        // An implicit TRUE must not add a Probe on write-back.
        record.probe = ConfigProbe::fromJson("TRUE");
        if (!record.probe)
        {
            return false;
        }
        record.probe->probeStmt.clear();
    }
    exposesRecords.push_back(std::move(record));

    return true;
}

static bool parseExposes(std::vector<ExposesRecord>& exposesRecords,
                         const nlohmann::json::object_t& config,
                         bool isPlatform)
{
    auto findExposes = config.find("Exposes");

    if (findExposes == config.end())
    {
        lg2::error("No 'Exposes' array");
        return false;
    }

    const auto* exposesArray =
        findExposes->second.get_ptr<const nlohmann::json::array_t*>();

    if (exposesArray == nullptr)
    {
        lg2::error("'Exposes' array has wrong type");
        return false;
    }

    for (const nlohmann::json& item : *exposesArray)
    {
        const nlohmann::json::object_t* obj =
            item.get_ptr<const nlohmann::json::object_t*>();
        if (obj == nullptr)
        {
            lg2::error("record was not an object");
            return false;
        }
        if (!parseExposesRecord(exposesRecords, obj, isPlatform))
        {
            return false;
        }
    }
    return true;
}

static bool parseExtraInterfaces(
    std::flat_map<std::string, nlohmann::json::object_t>& extraInterfaces,
    const nlohmann::json::object_t& config)
{
    // parse extra interfaces
    for (const auto& [key, value] : config)
    {
        if (key.starts_with("xyz.openbmc_project."))
        {
            const nlohmann::json::object_t* obj =
                value.get_ptr<const nlohmann::json::object_t*>();
            if (obj == nullptr)
            {
                lg2::error("record was not an object");
                return false;
            }
            extraInterfaces.insert_or_assign(key, *obj);
        }
    }

    return true;
}

EMConfig::EMConfig(const nlohmann::json::object_t& config)
{
    std::expected<void, std::string> result;

    result = getConfigProp<std::string>(config, "Name", name);
    if (!result.has_value())
    {
        throw std::invalid_argument(result.error());
    }

    result = getConfigProp<std::string>(config, "Type", type);
    if (!result.has_value())
    {
        throw std::invalid_argument(result.error());
    }

    auto it = config.find("Probe");
    if (it == config.end())
    {
        throw std::invalid_argument("No 'Probe' statement");
    }
    auto parsed = ConfigProbe::fromJson(it->second);
    if (!parsed)
    {
        throw std::invalid_argument(
            std::format("invalid Probe statement in configuration '{}'", name));
    }
    probe = std::move(*parsed);
    if (!parseExposes(exposesRecords, config, type == "Platform"))
    {
        throw std::invalid_argument("could not parse Exposes array");
    }

    if (!parseExtraInterfaces(extraInterfaces, config))
    {
        throw std::invalid_argument("could not parse extra DBus interfaces");
    }
}

nlohmann::json EMConfig::toJson() const
{
    return toJsonObject();
}

nlohmann::json::object_t EMConfig::toJsonObject() const
{
    nlohmann::json::object_t res;

    res["Name"] = name;
    res["Type"] = type;

    res["Probe"] = probe.toJson();

    res["Exposes"] = nlohmann::json::array_t();
    for (const ExposesRecord& record : exposesRecords)
    {
        res["Exposes"].push_back(record.toJson());
    }

    for (const auto& [k, v] : extraInterfaces)
    {
        res[k] = v;
    }

    return res;
}
