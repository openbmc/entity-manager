
#include "em_config.hpp"

#include "../dbus_util.hpp"
#include "probe_parser.hpp"

#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>

#include <expected>
#include <unordered_set>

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

static bool parseProbe(std::vector<std::string>& probeStmt,
                       bool& isArrayProbeStmt,
                       const nlohmann::json::object_t& config)
{
    auto findProbe = config.find("Probe");

    if (findProbe == config.end())
    {
        lg2::error("No 'Probe' statement");
        return false;
    }

    if (findProbe->second.type() == nlohmann::json::value_t::array)
    {
        isArrayProbeStmt = true;
        const auto* probeArray =
            findProbe->second.get_ptr<const nlohmann::json::array_t*>();

        for (auto p : *probeArray)
        {
            const std::string* probeStrPtr = p.get_ptr<const std::string*>();

            if (probeStrPtr == nullptr)
            {
                lg2::error("'Probe' statement array member was not a string");
                return false;
            }

            probeStmt.push_back(*probeStrPtr);
        }
    }
    else
    {
        isArrayProbeStmt = false;
        const std::string* probeStrPtr =
            findProbe->second.get_ptr<const std::string*>();

        if (probeStrPtr == nullptr)
        {
            lg2::error("'Probe' statement was not a string");
            return false;
        }

        probeStmt.push_back(*probeStrPtr);
    }
    return true;
}

static bool parseExposesRecord(std::vector<ExposesRecord>& exposesRecords,
                               const nlohmann::json::object_t* obj)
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

    exposesRecords.emplace_back(*obj);

    return true;
}

static bool parseExposes(std::vector<ExposesRecord>& exposesRecords,
                         const nlohmann::json::object_t& config)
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
        if (!parseExposesRecord(exposesRecords, obj))
        {
            return false;
        }
    }
    return true;
}

static bool parseExtraInterfaces(std::vector<ExtraObject>& extraObjects,
                                 const nlohmann::json::object_t& config)
{
    // The configuration's own interfaces form a single unnamed ExtraObject.
    ExtraObject extra;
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
            extra.interfaces.insert_or_assign(key, *obj);
        }
    }

    if (!extra.interfaces.empty())
    {
        extraObjects.push_back(std::move(extra));
    }

    return true;
}

static bool parseExtraObject(std::vector<ExtraObject>& extraObjects,
                             const nlohmann::json::object_t& obj)
{
    ExtraObject extra;
    std::string name;
    auto result = getConfigProp<std::string>(obj, "Name", name);
    if (!result.has_value())
    {
        lg2::error("Error: {ERROR}", "ERROR", result.error());
        return false;
    }
    if (name.empty())
    {
        lg2::error("Extra record 'Name' was empty");
        return false;
    }

    auto findInterfaces = obj.find("Interfaces");
    if (findInterfaces == obj.end())
    {
        lg2::error("Extra record '{NAME}' has no 'Interfaces'", "NAME", name);
        return false;
    }

    if (obj.size() != 2)
    {
        lg2::error("Extra record '{NAME}' has unexpected properties", "NAME",
                   name);
        return false;
    }

    const auto* interfacesObj =
        findInterfaces->second.get_ptr<const nlohmann::json::object_t*>();
    if (interfacesObj == nullptr)
    {
        lg2::error("Extra record '{NAME}' 'Interfaces' has wrong type", "NAME",
                   name);
        return false;
    }

    for (const auto& [key, value] : *interfacesObj)
    {
        const auto* intfObj = value.get_ptr<const nlohmann::json::object_t*>();
        if (intfObj == nullptr)
        {
            lg2::error("Extra interface '{INTF}' of '{NAME}' was not an object",
                       "INTF", key, "NAME", name);
            return false;
        }
        if (!key.starts_with("xyz.openbmc_project.") ||
            !dbus_util::validateDBusInterfaceSegments(key))
        {
            lg2::error("Extra interface '{INTF}' of '{NAME}' is not a valid "
                       "OpenBMC D-Bus interface",
                       "INTF", key, "NAME", name);
            return false;
        }
        extra.interfaces.insert_or_assign(key, *intfObj);
    }

    if (extra.interfaces.empty())
    {
        lg2::error("Extra record '{NAME}' has no interfaces", "NAME", name);
        return false;
    }

    extra.name = std::move(name);
    extraObjects.emplace_back(std::move(extra));
    return true;
}

static bool parseExtra(std::vector<ExtraObject>& extraObjects,
                       const nlohmann::json::object_t& config)
{
    auto findExtra = config.find("Extra");
    if (findExtra == config.end())
    {
        return true;
    }

    const auto* extraArray =
        findExtra->second.get_ptr<const nlohmann::json::array_t*>();
    if (extraArray == nullptr)
    {
        lg2::error("'Extra' array has wrong type");
        return false;
    }

    if (extraArray->empty())
    {
        lg2::error("'Extra' array must not be empty");
        return false;
    }

    std::unordered_set<std::string> seenNames;
    for (const nlohmann::json& item : *extraArray)
    {
        const auto* obj = item.get_ptr<const nlohmann::json::object_t*>();
        if (obj == nullptr)
        {
            lg2::error("Extra record was not an object");
            return false;
        }
        if (!parseExtraObject(extraObjects, *obj))
        {
            return false;
        }
        const auto& childName = extraObjects.back().name;
        if (!childName.has_value())
        {
            return false;
        }
        const auto& name = *childName;
        if (!seenNames.insert(name).second)
        {
            lg2::error("Duplicate Extra record Name '{NAME}'", "NAME", name);
            return false;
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

    if (!parseProbe(probeStmt, isArrayProbeStmt, config))
    {
        throw std::invalid_argument("could not parse Probe stmt");
    }
    std::optional<probe::ParsedProbe> parsed =
        probe::parseProbeCommand(probeStmt);
    if (!parsed)
    {
        throw std::invalid_argument(
            std::format("invalid Probe statement in configuration '{}'", name));
    }
    probeTokens = std::move(parsed->tokens);
    probeAst = std::make_shared<const probe::Ast>(std::move(parsed->ast));
    if (!parseExposes(exposesRecords, config))
    {
        throw std::invalid_argument("could not parse Exposes array");
    }

    if (!parseExtraInterfaces(extraObjects, config))
    {
        throw std::invalid_argument("could not parse extra DBus interfaces");
    }

    if (!parseExtra(extraObjects, config))
    {
        throw std::invalid_argument("could not parse Extra array");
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

    // probe statement should round-trip unchanged
    if (!isArrayProbeStmt && probeStmt.size() == 1)
    {
        res["Probe"] = probeStmt.at(0);
    }
    else
    {
        res["Probe"] = nlohmann::json::array_t();
        for (const auto& probe : probeStmt)
        {
            res["Probe"].push_back(probe);
        }
    }

    res["Exposes"] = nlohmann::json::array_t();
    for (const ExposesRecord& record : exposesRecords)
    {
        if (record.deleted())
        {
            res["Exposes"].push_back(nullptr);
        }
        else
        {
            res["Exposes"].push_back(record.json);
        }
    }

    nlohmann::json::array_t extraArr;
    for (const auto& extra : extraObjects)
    {
        const auto& childName = extra.name;
        if (!childName.has_value())
        {
            // Unnamed entries serialize back to top-level interface keys.
            for (const auto& [k, v] : extra.interfaces)
            {
                res[k] = v;
            }
            continue;
        }
        if (childName->empty())
        {
            // A template can resolve the Name to empty; don't cache it,
            // since EMConfig::fromJson rejects empty Names.
            continue;
        }
        nlohmann::json::object_t extraObj;
        extraObj["Name"] = *childName;
        nlohmann::json::object_t interfacesObj;
        for (const auto& [k, v] : extra.interfaces)
        {
            interfacesObj[k] = v;
        }
        extraObj["Interfaces"] = std::move(interfacesObj);
        extraArr.emplace_back(std::move(extraObj));
    }
    if (!extraArr.empty())
    {
        res["Extra"] = std::move(extraArr);
    }

    return res;
}

EMConfigProbe EMConfigProbe::fromConfig(EMConfig config)
{
    EMConfigProbe probe;
    probe.name = config.name;
    probe.type = config.type;
    probe.probeStmt = config.probeStmt;
    probe.probeTokens = config.probeTokens;
    probe.probeAst = config.probeAst;
    probe.inMemoryConfig = std::make_shared<const EMConfig>(std::move(config));
    return probe;
}

EMConfigProbe EMConfigProbe::fromParsed(EMConfig&& config,
                                        EMConfigSource source)
{
    EMConfigProbe probe;
    probe.name = std::move(config.name);
    probe.type = std::move(config.type);
    probe.probeStmt = std::move(config.probeStmt);
    probe.probeTokens = std::move(config.probeTokens);
    probe.probeAst = std::move(config.probeAst);
    probe.source = std::move(source);
    return probe;
}
