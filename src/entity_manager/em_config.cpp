
#include "em_config.hpp"

#include "../dbus_util.hpp"
#include "probe_parser.hpp"
#include "utils.hpp"

#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>

#include <algorithm>
#include <cstdint>
#include <expected>
#include <map>
#include <optional>
#include <unordered_set>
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

std::string EMConfig::overriddenKey(const std::string& type, uint64_t bus,
                                    uint64_t address)
{
    return std::format("{} {} {}", type, bus, address);
}

std::optional<EMConfig> EMConfig::fromJson(const nlohmann::json& config,
                                           bool fromCache)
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
        return EMConfig(*obj, fromCache);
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

// A scan does not expand templates in Overrides, so a $ in one would reach the
// record it selects as text.
static bool containsTemplate(const nlohmann::json& value)
{
    if (const std::string* str = value.get_ptr<const std::string*>())
    {
        return str->contains('$');
    }
    if (value.is_structured())
    {
        return std::ranges::any_of(value, containsTemplate);
    }
    return false;
}

// A file writes an Address as text such as "0x1f", but the record it selects
// holds a number after template expansion, so the text is parsed to a number
// to compare equal.
static std::optional<uint64_t> parseSelector(const nlohmann::json& value)
{
    // Both forms reach here because a configuration file gives an unsigned
    // number and one built in code, as in a test, a signed one.
    if (value.is_number_unsigned() ||
        (value.is_number_integer() && value.get<int64_t>() >= 0))
    {
        return value.get<uint64_t>();
    }
    if (const std::string* str = value.get_ptr<const std::string*>())
    {
        return em_utils::parseAsNumber(*str);
    }
    return std::nullopt;
}

static void parseOverride(std::vector<EMOverride>& overrides,
                          const nlohmann::json& item)
{
    const nlohmann::json::object_t* obj =
        item.get_ptr<const nlohmann::json::object_t*>();
    if (obj == nullptr)
    {
        throw std::invalid_argument("Overrides record was not an object");
    }

    for (const auto& [key, value] : *obj)
    {
        if (key != "Address" && key != "Bus" && key != "Name" &&
            key != "Properties" && key != "TargetType")
        {
            throw std::invalid_argument(
                std::format("Overrides record has unknown property '{}'", key));
        }
        if (containsTemplate(value))
        {
            throw std::invalid_argument(std::format(
                "Overrides property '{}' contains a template", key));
        }
    }

    EMOverride record;
    std::expected<void, std::string> result =
        getConfigProp<std::string>(*obj, "Name", record.name);
    if (result.has_value())
    {
        result =
            getConfigProp<std::string>(*obj, "TargetType", record.targetType);
    }
    if (result.has_value())
    {
        result = getConfigProp<nlohmann::json::object_t>(*obj, "Properties",
                                                         record.properties);
    }
    if (!result.has_value())
    {
        throw std::invalid_argument("Overrides record: " + result.error());
    }
    if (record.properties.empty())
    {
        throw std::invalid_argument("Overrides record has no Properties");
    }

    for (const auto& [key, number] :
         {std::pair<const char*, uint64_t*>{"Bus", &record.bus},
          std::pair<const char*, uint64_t*>{"Address", &record.address}})
    {
        auto it = obj->find(key);
        std::optional<uint64_t> parsed =
            it == obj->end() ? std::nullopt : parseSelector(it->second);
        if (!parsed.has_value())
        {
            throw std::invalid_argument(std::format(
                "Overrides record '{}' needs a numeric {}", record.name, key));
        }
        *number = *parsed;
    }
    overrides.push_back(std::move(record));
}

static void parseOverrides(std::vector<EMOverride>& overrides,
                           const nlohmann::json::object_t& config,
                           const std::string& type)
{
    auto find = config.find("Overrides");
    if (find == config.end())
    {
        return;
    }
    if (type != "Platform")
    {
        throw std::invalid_argument(
            "Overrides are only accepted in a Platform configuration");
    }
    const auto* array = find->second.get_ptr<const nlohmann::json::array_t*>();
    if (array == nullptr)
    {
        throw std::invalid_argument("'Overrides' array has wrong type");
    }
    for (const nlohmann::json& item : *array)
    {
        parseOverride(overrides, item);
    }
}

static void parseOverriddenValues(
    std::map<std::string, std::map<std::string, EMOverriddenValue>>& values,
    const nlohmann::json::object_t& config)
{
    auto find = config.find("OverriddenValues");
    if (find == config.end())
    {
        return;
    }
    const auto* records =
        find->second.get_ptr<const nlohmann::json::object_t*>();
    if (records == nullptr)
    {
        throw std::invalid_argument("'OverriddenValues' has wrong type");
    }
    for (const auto& [key, properties] : *records)
    {
        const auto* object =
            properties.get_ptr<const nlohmann::json::object_t*>();
        if (object == nullptr)
        {
            throw std::invalid_argument(
                "'OverriddenValues' record is not an object");
        }
        for (const auto& [property, value] : *object)
        {
            const auto* pair = value.get_ptr<const nlohmann::json::object_t*>();
            if (pair == nullptr || !pair->contains("Applied"))
            {
                throw std::invalid_argument(std::format(
                    "'OverriddenValues' property '{}' has no Applied value",
                    property));
            }
            EMOverriddenValue parsed;
            parsed.applied = pair->at("Applied");
            if (auto original = pair->find("Original"); original != pair->end())
            {
                parsed.original = original->second;
            }
            values[key].insert_or_assign(property, std::move(parsed));
        }
    }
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

EMConfig::EMConfig(const nlohmann::json::object_t& config, bool fromCache)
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

    parseOverrides(overrides, config, type);

    if (fromCache)
    {
        parseOverriddenValues(overriddenValues, config);
    }
    else if (config.contains("OverriddenValues"))
    {
        throw std::invalid_argument(
            "'OverriddenValues' is only accepted from the cache");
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

    if (!overrides.empty())
    {
        nlohmann::json::array_t records;
        for (const EMOverride& record : overrides)
        {
            records.push_back({{"Address", record.address},
                               {"Bus", record.bus},
                               {"Name", record.name},
                               {"Properties", record.properties},
                               {"TargetType", record.targetType}});
        }
        res["Overrides"] = std::move(records);
    }

    if (!overriddenValues.empty())
    {
        nlohmann::json::object_t records;
        for (const auto& [key, properties] : overriddenValues)
        {
            nlohmann::json::object_t object;
            for (const auto& [property, value] : properties)
            {
                nlohmann::json::object_t pair{{"Applied", value.applied}};
                if (value.original.has_value())
                {
                    pair["Original"] = *value.original;
                }
                object[property] = std::move(pair);
            }
            records[key] = std::move(object);
        }
        res["OverriddenValues"] = std::move(records);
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
