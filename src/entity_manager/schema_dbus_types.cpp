#include "schema_dbus_types.hpp"

#include "utils.hpp"

#include <phosphor-logging/lg2.hpp>

#include <cmath>
#include <fstream>
#include <functional>
#include <limits>
#include <system_error>
#include <type_traits>
#include <utility>

namespace schema_dbus_types
{

std::string recordInterface(std::string_view recordType)
{
    return std::string("xyz.openbmc_project.Configuration.").append(recordType);
}

// The most "$ref"s followed for one property, which also stops references
// that lead back to themselves.
static constexpr int maxRefDepth = 8;

// A definition a "$ref" names, with the schema it is in, since a "$ref"
// inside it is relative to that schema rather than to the referring one.
struct Definition
{
    const nlohmann::json* node;
    std::filesystem::path schemaName;
};

// Follows a property's "$ref", which names a definition either in the same
// schema ("#/$defs/...") or in another one ("other.json#/$defs/..."), the
// other schema's path being relative to the referring schema's own directory
// or else to the schema directory.
static std::optional<Definition> resolveRef(
    const nlohmann::json& property, const std::filesystem::path& schemaName,
    const Schemas& schemas)
{
    auto ref = property.find("$ref");
    if (ref == property.end() || !ref->is_string())
    {
        return std::nullopt;
    }

    const std::string& target = ref->get_ref<const std::string&>();
    const size_t hash = target.find('#');
    const std::filesystem::path file = target.substr(0, hash);
    const std::string pointer =
        hash == std::string::npos ? "" : target.substr(hash + 1);

    auto schema = schemas.find(schemaName);
    if (!file.empty())
    {
        schema =
            schemas.find((schemaName.parent_path() / file).lexically_normal());
        if (schema == schemas.end())
        {
            schema = schemas.find(file);
        }
    }
    if (schema == schemas.end())
    {
        return std::nullopt;
    }

    try
    {
        return Definition{
            &schema->second.at(nlohmann::json::json_pointer(pointer)),
            schema->first};
    }
    catch (const nlohmann::json::exception&)
    {
        return std::nullopt;
    }
}

// The first definition along a chain of "$ref"s up to maxRefDepth long,
// starting at the property itself, that matches.
static std::optional<Definition> followRefs(
    const nlohmann::json& property, const std::filesystem::path& schemaName,
    const Schemas& schemas,
    const std::function<bool(const nlohmann::json&)>& matches)
{
    Definition definition{&property, schemaName};
    for (int depth = 0;; depth++)
    {
        if (!definition.node->is_object())
        {
            return std::nullopt;
        }
        if (matches(*definition.node))
        {
            return definition;
        }
        if (depth == maxRefDepth)
        {
            return std::nullopt;
        }
        std::optional<Definition> next =
            resolveRef(*definition.node, definition.schemaName, schemas);
        if (!next)
        {
            return std::nullopt;
        }
        definition = std::move(*next);
    }
}

// The record Types a definition describes, from the const or enum its Type
// property is restricted to.
static std::vector<std::string> recordTypes(const nlohmann::json& properties)
{
    std::vector<std::string> types;
    auto type = properties.find("Type");
    if (type == properties.end() || !type->is_object())
    {
        return types;
    }

    auto constType = type->find("const");
    if (constType != type->end() && constType->is_string())
    {
        types.emplace_back(constType->get<std::string>());
    }
    auto enumTypes = type->find("enum");
    if (enumTypes != type->end() && enumTypes->is_array())
    {
        for (const auto& enumType : *enumTypes)
        {
            if (enumType.is_string())
            {
                types.emplace_back(enumType.get<std::string>());
            }
        }
    }
    return types;
}

SchemaDBusTypes::SchemaDBusTypes(const std::filesystem::path& schemaDirectory)
{
    Schemas schemas;
    // Walked with error codes throughout, so that a directory that cannot be
    // read ends the walk rather than throwing out of entity-manager's startup.
    std::error_code ec;
    for (std::filesystem::recursive_directory_iterator it(schemaDirectory, ec);
         !ec && it != std::filesystem::recursive_directory_iterator();
         it.increment(ec))
    {
        const std::filesystem::directory_entry& entry = *it;
        std::error_code fileEc;
        if (!entry.is_regular_file(fileEc) ||
            entry.path().extension() != ".json")
        {
            continue;
        }

        std::ifstream file(entry.path());
        nlohmann::json schema =
            nlohmann::json::parse(file, nullptr, false, true);
        if (schema.is_discarded())
        {
            lg2::error("Cannot parse schema {PATH} for D-Bus types", "PATH",
                       entry.path());
            continue;
        }
        schemas.emplace(entry.path().lexically_relative(schemaDirectory),
                        std::move(schema));
    }

    if (ec)
    {
        lg2::error("Cannot read schemas in {PATH} for D-Bus types: {ERR}",
                   "PATH", schemaDirectory, "ERR", ec.message());
    }

    for (const auto& [schemaName, schema] : schemas)
    {
        addSchema(schema, schemaName, schemas);
    }
}

// The properties of a definition whose schema names their D-Bus type.
static SchemaDBusTypes::PropertyTypes propertyTypes(
    const nlohmann::json& properties, const std::filesystem::path& schemaName,
    const Schemas& schemas)
{
    SchemaDBusTypes::PropertyTypes typed;
    for (const auto& [name, property] : properties.items())
    {
        std::optional<Definition> resolved = followRefs(
            property, schemaName, schemas, [](const nlohmann::json& node) {
                return node.contains("x-dbus-type");
            });
        if (!resolved)
        {
            continue;
        }
        const nlohmann::json& dbusType = resolved->node->at("x-dbus-type");
        if (!dbusType.is_string())
        {
            continue;
        }
        if (!isKnownDBusType(dbusType.get_ref<const std::string&>()))
        {
            // Rejected here rather than when every value fails to convert,
            // which would leave out every interface of the definition.
            lg2::error(
                "Schema {SCHEMA} names unknown D-Bus type {DBUS_TYPE} for property {PROPERTY}, ignoring it",
                "SCHEMA", schemaName, "DBUS_TYPE", dbusType.get<std::string>(),
                "PROPERTY", name);
            continue;
        }
        typed.insert_or_assign(name, dbusType.get<std::string>());
    }
    return typed;
}

// Only a marked property counts as a reference, since other arrays of strings
// in a record are not sensor names.
static std::vector<std::string> referenceProperties(
    const nlohmann::json& properties, const std::filesystem::path& schemaName,
    const Schemas& schemas)
{
    std::vector<std::string> marked;
    for (const auto& [name, property] : properties.items())
    {
        std::optional<Definition> resolved = followRefs(
            property, schemaName, schemas, [](const nlohmann::json& node) {
                return node.contains("x-references-sensor-name");
            });
        if (resolved && resolved->node->at("x-references-sensor-name") == true)
        {
            marked.push_back(name);
        }
    }
    return marked;
}

// The definition of a board property named after the D-Bus interface it is
// published as, such as xyz.openbmc_project.Inventory.Item.Drive.
static std::optional<Definition> interfaceDefinition(
    const std::string& name, const nlohmann::json& property,
    const std::filesystem::path& schemaName, const Schemas& schemas)
{
    if (!name.starts_with("xyz.openbmc_project."))
    {
        return std::nullopt;
    }
    return followRefs(
        property, schemaName, schemas, [](const nlohmann::json& node) {
            auto properties = node.find("properties");
            return properties != node.end() && properties->is_object();
        });
}

void SchemaDBusTypes::addSchema(const nlohmann::json& schema,
                                const std::filesystem::path& schemaName,
                                const Schemas& schemas)
{
    auto defs = schema.find("$defs");
    if (defs == schema.end() || !defs->is_object())
    {
        return;
    }

    for (const auto& def : *defs)
    {
        if (!def.is_object())
        {
            continue;
        }
        auto properties = def.find("properties");
        if (properties == def.end() || !properties->is_object())
        {
            continue;
        }

        const std::vector<std::string> recordTypeNames =
            recordTypes(*properties);
        if (!recordTypeNames.empty())
        {
            const PropertyTypes recordProperties =
                propertyTypes(*properties, schemaName, schemas);
            const std::vector<std::string> references =
                referenceProperties(*properties, schemaName, schemas);
            for (const std::string& type : recordTypeNames)
            {
                add(recordInterface(type), recordProperties);
                for (const std::string& property : references)
                {
                    sensorReferences[recordInterface(type)].insert(property);
                }
            }
        }

        for (const auto& [name, property] : properties->items())
        {
            std::optional<Definition> interface =
                interfaceDefinition(name, property, schemaName, schemas);
            if (!interface)
            {
                continue;
            }
            add(name, propertyTypes(interface->node->at("properties"),
                                    interface->schemaName, schemas));
        }
    }
}

void SchemaDBusTypes::add(const std::string& interface,
                          const PropertyTypes& properties)
{
    if (properties.empty())
    {
        return;
    }
    PropertyTypes& known = types[interface];
    for (const auto& [property, dbusType] : properties)
    {
        auto [it, inserted] = known.try_emplace(property, dbusType);
        if (!inserted && it->second != dbusType)
        {
            lg2::error(
                "Schemas name both {FIRST} and {SECOND} as the D-Bus type of {INTF} property {PROPERTY}, using {FIRST}",
                "FIRST", it->second, "SECOND", dbusType, "INTF", interface,
                "PROPERTY", property);
        }
    }
}

std::optional<std::string_view> SchemaDBusTypes::find(
    std::string_view interface, std::string_view property) const
{
    auto properties = types.find(interface);
    if (properties == types.end())
    {
        return std::nullopt;
    }
    auto dbusType = properties->second.find(property);
    if (dbusType == properties->second.end())
    {
        return std::nullopt;
    }
    return dbusType->second;
}

bool SchemaDBusTypes::refersToSensors(std::string_view interface,
                                      std::string_view property) const
{
    auto properties = sensorReferences.find(interface);
    return properties != sensorReferences.end() &&
           properties->second.contains(property);
}

using Number = std::variant<uint64_t, int64_t, double>;

// A number, or a string that template substitution would have turned into
// one.
static std::optional<Number> toNumber(const nlohmann::json& value)
{
    if (value.is_number_unsigned())
    {
        return value.get<uint64_t>();
    }
    if (value.is_number_integer())
    {
        return value.get<int64_t>();
    }
    if (value.is_number_float())
    {
        return value.get<double>();
    }
    if (value.is_string())
    {
        std::optional<uint64_t> number =
            em_utils::parseAsNumber(value.get_ref<const std::string&>());
        if (number)
        {
            return *number;
        }
    }
    return std::nullopt;
}

template <typename T>
static std::optional<T> toScalar(const nlohmann::json& value)
{
    if constexpr (std::is_same_v<T, bool>)
    {
        if (!value.is_boolean())
        {
            return std::nullopt;
        }
        return value.get<bool>();
    }
    else if constexpr (std::is_same_v<T, std::string>)
    {
        if (!value.is_string())
        {
            return std::nullopt;
        }
        return value.get<std::string>();
    }
    else
    {
        std::optional<Number> number = toNumber(value);
        if (!number)
        {
            return std::nullopt;
        }
        return std::visit(
            [](auto n) -> std::optional<T> {
                if constexpr (std::is_floating_point_v<T>)
                {
                    return static_cast<T>(n);
                }
                else if constexpr (std::is_floating_point_v<decltype(n)>)
                {
                    // A settable number is published and written back as a
                    // double, so a whole number such as 3.0 still stands for
                    // an integer. A fraction has no integer to stand for it.
                    if (!std::isfinite(n) || std::trunc(n) != n ||
                        n < static_cast<double>(
                                std::numeric_limits<T>::min()) ||
                        n >= std::ldexp(1.0, std::numeric_limits<T>::digits))
                    {
                        return std::nullopt;
                    }
                    return static_cast<T>(n);
                }
                else
                {
                    if (!std::in_range<T>(n))
                    {
                        return std::nullopt;
                    }
                    return static_cast<T>(n);
                }
            },
            *number);
    }
}

template <typename T>
static std::optional<DBusValue> convert(const nlohmann::json& value, bool array)
{
    if (!array)
    {
        std::optional<T> scalar = toScalar<T>(value);
        if (!scalar)
        {
            return std::nullopt;
        }
        return DBusValue{*scalar};
    }

    if (!value.is_array())
    {
        return std::nullopt;
    }
    std::vector<T> values;
    values.reserve(value.size());
    for (const auto& element : value)
    {
        std::optional<T> scalar = toScalar<T>(element);
        if (!scalar)
        {
            return std::nullopt;
        }
        values.emplace_back(*scalar);
    }
    return DBusValue{std::move(values)};
}

// Splits "array[T]" into T and whether it is an array.
static std::pair<std::string_view, bool> elementType(std::string_view dbusType)
{
    constexpr std::string_view arrayPrefix = "array[";
    if (dbusType.starts_with(arrayPrefix) && dbusType.ends_with(']'))
    {
        return {dbusType.substr(arrayPrefix.size(),
                                dbusType.size() - arrayPrefix.size() - 1),
                true};
    }
    return {dbusType, false};
}

bool isKnownDBusType(std::string_view dbusType)
{
    std::string_view element = elementType(dbusType).first;
    return element == "byte" || element == "int64" || element == "uint64" ||
           element == "double" || element == "string" || element == "boolean";
}

std::optional<DBusValue> toDBusValue(std::string_view dbusType,
                                     const nlohmann::json& value)
{
    auto [element, array] = elementType(dbusType);
    dbusType = element;

    if (dbusType == "byte")
    {
        return convert<uint8_t>(value, array);
    }
    if (dbusType == "int64")
    {
        return convert<int64_t>(value, array);
    }
    if (dbusType == "uint64")
    {
        return convert<uint64_t>(value, array);
    }
    if (dbusType == "double")
    {
        return convert<double>(value, array);
    }
    if (dbusType == "string")
    {
        return convert<std::string>(value, array);
    }
    if (dbusType == "boolean")
    {
        return convert<bool>(value, array);
    }
    return std::nullopt;
}

} // namespace schema_dbus_types
