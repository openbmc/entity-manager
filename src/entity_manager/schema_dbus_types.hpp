#pragma once

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <flat_map>
#include <flat_set>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace schema_dbus_types
{

// A value converted to the D-Bus type its schema names, ready to publish.
using DBusValue =
    std::variant<bool, uint8_t, int64_t, uint64_t, double, std::string,
                 std::vector<bool>, std::vector<uint8_t>, std::vector<int64_t>,
                 std::vector<uint64_t>, std::vector<double>,
                 std::vector<std::string>>;

// Every schema, by its path relative to the schema directory.
using Schemas =
    std::flat_map<std::filesystem::path, nlohmann::json, std::less<>>;

// The D-Bus interface a record of recordType is published on.
std::string recordInterface(std::string_view recordType);

// The D-Bus types the schemas name with "x-dbus-type" for the properties of
// each D-Bus interface: the interface of a record, and an interface such as
// xyz.openbmc_project.Inventory.Item.Drive that a board configuration
// publishes from a property of that name. The type a value has in a
// configuration file is not always the type it is published as: a number is
// often written as a string so that it can hold a template, and only the
// schema can say it is meant to be a number.
class SchemaDBusTypes
{
  public:
    SchemaDBusTypes() = default;

    // Reads every schema under schemaDirectory. A schema that cannot be read
    // contributes nothing, so its records are published as before.
    explicit SchemaDBusTypes(const std::filesystem::path& schemaDirectory);

    // Adds the record and interface definitions of one schema. schemas is
    // used to resolve a property that refers to another definition.
    void addSchema(const nlohmann::json& schema,
                   const std::filesystem::path& schemaName,
                   const Schemas& schemas);

    // The D-Bus type a property of interface is published as, if its schema
    // names one.
    std::optional<std::string_view> find(std::string_view interface,
                                         std::string_view property) const;

    // Renaming a sensor is only safe when what refers to its old name is
    // known, so the schemas mark the properties that hold sensor names with
    // "x-references-sensor-name".
    bool refersToSensors(std::string_view interface,
                         std::string_view property) const;

    // The D-Bus type of each property that names one.
    using PropertyTypes = std::flat_map<std::string, std::string, std::less<>>;

  private:
    void add(const std::string& interface, const PropertyTypes& properties);

    std::flat_map<std::string, PropertyTypes, std::less<>> types;
    std::flat_map<std::string, std::flat_set<std::string, std::less<>>,
                  std::less<>>
        sensorReferences;
};

// Whether dbusType is a type x-dbus-type can name, such as "uint64" or
// "array[byte]".
bool isKnownDBusType(std::string_view dbusType);

// Converts a configuration value to dbusType, or returns std::nullopt if it
// cannot be published as that type. A string is converted to a number the
// way template substitution converts one, so a value that is still a string
// here was neither a number nor a template that resolved to one.
std::optional<DBusValue> toDBusValue(std::string_view dbusType,
                                     const nlohmann::json& value);

} // namespace schema_dbus_types
