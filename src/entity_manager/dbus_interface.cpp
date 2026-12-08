#include "dbus_interface.hpp"

#include "../dbus_util.hpp"
#include "config_pointer.hpp"
#include "config_validation.hpp"
#include "configuration.hpp"
#include "perform_probe.hpp"
#include "schema_dbus_types.hpp"
#include "utils.hpp"

#include <org/freedesktop/DBus/Error/event.hpp>
#include <phosphor-logging/lg2.hpp>
#include <xyz/openbmc_project/Configuration/Object/common.hpp>

#include <algorithm>
#include <flat_map>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

using Failed = sdbusplus::error::org::freedesktop::d_bus::Error::Failed;

namespace dbus_interface
{

using ConfigObject =
    sdbusplus::common::xyz::openbmc_project::configuration::Object;

EMDBusInterface::EMDBusInterface(
    boost::asio::io_context& io, sdbusplus::asio::object_server& objServer,
    const std::filesystem::path& schemaDirectory, ConfigCache& configCache,
    RecordsChanged recordsChanged, WriteOverrideInput writeInput) :
    io(io), objServer(objServer), configCache(configCache),
    recordsChanged(std::move(recordsChanged)),
    writeInput(std::move(writeInput)), schemaDirectory(schemaDirectory),
    schemaDBusTypes(schemaDirectory)
{}

static constexpr const char* exposesSchema =
    "exposes_record.json#/$defs/EMExposesElement";

static bool validateProperty(const ConfigPointer& target,
                             const nlohmann::json& value,
                             const SystemConfiguration& configuration,
                             const std::filesystem::path& schemaDirectory)
{
    auto board = configuration.find(target.boardId);
    if (board == configuration.end() || !target.exposesIndex ||
        *target.exposesIndex >= board->second.exposesRecords.size() ||
        !target.propertyName)
    {
        return false;
    }
    const auto& record =
        board->second.exposesRecords[*target.exposesIndex].json;
    auto field = record.find(*target.propertyName);
    if (field == record.end())
    {
        return false;
    }

    // A resolved Address may no longer be a string, so checking the entire
    // sensor record could reject an unrelated threshold or polling change.
    const char* schema = exposesSchema;
    nlohmann::json candidate;
    if (target.memberName)
    {
        if (field->first == "Thresholds" && target.arrayIndex &&
            field->second.is_array() &&
            *target.arrayIndex < field->second.size())
        {
            candidate = field->second.at(*target.arrayIndex);
            schema = "legacy.json#/$defs/Types/Thresholds/items";
        }
        else if (field->first == "Polling" && !target.arrayIndex)
        {
            candidate = field->second;
            schema = "legacy.json#/$defs/Types/Polling";
        }
        else
        {
            return false;
        }
        if (!candidate.contains(*target.memberName))
        {
            return false;
        }
        candidate.at(*target.memberName) = value;
    }
    else
    {
        candidate = record;
        candidate.at(field->first) = value;
    }

    try
    {
        const config_validation::Validator validator(schemaDirectory, schema);
        return validator.validate(candidate);
    }
    catch (const std::exception& e)
    {
        lg2::error("Cannot validate {PROPERTY} for Set: {ERR}", "PROPERTY",
                   target.memberName.value_or(field->first), "ERR", e);
        throw Failed("METHOD", "Set", "DETAILS",
                     "Schema cannot be used to validate");
    }
}

bool writeProperty(const ConfigPointer& target, const nlohmann::json& value,
                   SystemConfiguration& configuration, ConfigCache& cache)
{
    if constexpr (!EM_CACHE_CONFIGURATION)
    {
        return setJsonFromPointer(target, value, configuration);
    }
    auto board = configuration.find(target.boardId);
    if (board == configuration.end())
    {
        return false;
    }
    // Save the board because the D-Bus value can differ from the stored JSON.
    EMConfig previous = board->second;
    if (!setJsonFromPointer(target, value, configuration))
    {
        lg2::error("error setting json field");
        return false;
    }
    if (!cache.writeJsonFiles(configuration))
    {
        board->second = std::move(previous);
        lg2::error("error setting json file");
        return false;
    }
    return true;
}

void tryIfaceInitialize(std::shared_ptr<sdbusplus::asio::dbus_interface>& iface)
{
    try
    {
        iface->initialize();
    }
    catch (std::exception& e)
    {
        lg2::error(
            "Unable to initialize dbus interface : {ERR} object Path : {PATH} interface name : {INTF}",
            "ERR", e, "PATH", iface->get_object_path(), "INTF",
            iface->get_interface_name());
    }
}

std::shared_ptr<sdbusplus::asio::dbus_interface>
    EMDBusInterface::createInterface(const sdbusplus::object_path& path,
                                     const std::string& interface,
                                     const std::string& parent, bool checkNull)
{
    // on first add we have no reason to check for null before add, as there
    // won't be any. For dynamically added interfaces, we check for null so that
    // a constant delete/add will not create a memory leak

    auto ptr = objServer.add_interface(path, interface);
    auto& dataVector = inventory.try_emplace(parent).first->second;
    if (checkNull)
    {
        auto it = std::find_if(dataVector.begin(), dataVector.end(),
                               [](const auto& p) { return p.expired(); });
        if (it != dataVector.end())
        {
            *it = ptr;
            return ptr;
        }
    }
    dataVector.emplace_back(ptr);
    return ptr;
}

void EMDBusInterface::addConfigObject(const sdbusplus::object_path& path,
                                      const std::string& parent)
{
    ConfigObjectRecords& configObject = configObjects[path];
    if (!configObject.iface.expired())
    {
        configObject.records++;
        return;
    }

    std::shared_ptr<sdbusplus::asio::dbus_interface> iface =
        createInterface(path, ConfigObject::interface, parent, true);
    tryIfaceInitialize(iface);
    configObject = {iface, 1};
}

void EMDBusInterface::removeConfigObject(const sdbusplus::object_path& path)
{
    auto configObject = configObjects.find(path);
    if (configObject == configObjects.end() ||
        --configObject->second.records > 0)
    {
        return;
    }

    if (std::shared_ptr<sdbusplus::asio::dbus_interface> iface =
            configObject->second.iface.lock())
    {
        objServer.remove_interface(iface);
    }
    configObjects.erase(configObject);
}

void EMDBusInterface::pruneConfigObjects()
{
    std::erase_if(configObjects, [](const auto& configObject) {
        return configObject.second.iface.expired();
    });
}

void EMDBusInterface::createDeleteObjectMethod(
    const ConfigPointer& configPtr,
    const std::shared_ptr<sdbusplus::asio::dbus_interface>& iface,
    SystemConfiguration& systemConfiguration)
{
    std::weak_ptr<sdbusplus::asio::dbus_interface> interface = iface;
    iface->register_method("Delete", [this, &systemConfiguration, interface,
                                      configPtr]() {
        std::shared_ptr<sdbusplus::asio::dbus_interface> dbusInterface =
            interface.lock();
        if (!dbusInterface)
        {
            // this technically can't happen as the pointer is pointing to
            // us
            throw Failed("METHOD", "Delete", "DETAILS",
                         "D-Bus interface no longer exists");
        }

        if (!configPtr.write(nullptr, systemConfiguration))
        {
            throw Failed("METHOD", "Delete", "DETAILS",
                         "Failed to remove configuration");
        }

        const sdbusplus::object_path path(dbusInterface->get_object_path());
        const bool isRecord = configPtr.exposesIndex && !configPtr.propertyName;
        if (isRecord)
        {
            EMConfig& config = systemConfiguration.at(configPtr.boardId);
            const size_t index = *configPtr.exposesIndex;
            config.addedAtRuntime.erase(index);
            std::erase_if(config.clearedReferences, [index](const auto& entry) {
                return entry.first == index;
            });
        }

        // todo(james): dig through sdbusplus to find out why we can't
        // delete it in a method call
        boost::asio::post(io, [dbusInterface, this, path, isRecord]() mutable {
            if (objServer.remove_interface(dbusInterface) && isRecord)
            {
                removeConfigObject(path);
            }
        });
        if (recordsChanged)
        {
            recordsChanged(nullptr);
        }

        if (!configCache.writeJsonFiles(systemConfiguration))
        {
            lg2::error("error setting json file");
            throw Failed("METHOD", "Delete", "DETAILS",
                         "Failed to write configuration files");
        }
    });
}

static bool checkArrayElementsSameType(const nlohmann::json& value)
{
    const nlohmann::json::array_t* arr =
        value.get_ptr<const nlohmann::json::array_t*>();
    if (arr == nullptr)
    {
        return false;
    }

    if (arr->empty())
    {
        return true;
    }

    nlohmann::json::value_t firstType = value[0].type();
    return std::ranges::all_of(value, [firstType](const nlohmann::json& el) {
        return el.type() == firstType;
    });
}

static nlohmann::json::value_t getDBusType(
    const nlohmann::json& value, nlohmann::json::value_t type,
    sdbusplus::asio::PropertyPermission permission)
{
    const bool array = value.type() == nlohmann::json::value_t::array;

    if (permission == sdbusplus::asio::PropertyPermission::readWrite)
    {
        // all settable numbers are doubles as it is difficult to always
        // create a configuration file with all whole numbers as decimals
        // i.e. 1.0
        if (array)
        {
            if (value[0].is_number())
            {
                return nlohmann::json::value_t::number_float;
            }
        }
        else if (value.is_number())
        {
            return nlohmann::json::value_t::number_float;
        }
    }

    return type;
}

static void populateInterfacePropertyFromJson(
    const ConfigPointer& path, const std::string& key,
    const nlohmann::json& value, nlohmann::json::value_t type,
    std::shared_ptr<sdbusplus::asio::dbus_interface>& iface,
    sdbusplus::asio::PropertyPermission permission, const PropertyWrite& write)
{
    const auto modifiedType = getDBusType(value, type, permission);

    switch (modifiedType)
    {
        case (nlohmann::json::value_t::boolean):
        {
            addValueToDBus<bool>(key, value, *iface, permission, path, write);
            break;
        }
        case (nlohmann::json::value_t::number_integer):
        {
            addValueToDBus<int64_t>(key, value, *iface, permission, path,
                                    write);
            break;
        }
        case (nlohmann::json::value_t::number_unsigned):
        {
            addValueToDBus<uint64_t>(key, value, *iface, permission, path,
                                     write);
            break;
        }
        case (nlohmann::json::value_t::number_float):
        {
            addValueToDBus<double>(key, value, *iface, permission, path, write);
            break;
        }
        case (nlohmann::json::value_t::string):
        {
            addValueToDBus<std::string>(key, value, *iface, permission, path,
                                        write);
            break;
        }
        default:
        {
            lg2::error(
                "Unexpected json type in system configuration {KEY}: {VALUE}",
                "KEY", key, "VALUE", value.type_name());
            break;
        }
    }
}

std::optional<EMDBusInterface::SchemaTypedValues>
    EMDBusInterface::convertSchemaTypes(
        std::string_view interface, const nlohmann::json::object_t& dict) const
{
    // A schema can name the D-Bus type a property is published as, which its
    // type in the configuration does not always say.
    SchemaTypedValues values;
    for (const auto& [key, value] : dict)
    {
        std::optional<std::string_view> dbusType =
            schemaDBusTypes.find(interface, key);
        if (!dbusType)
        {
            continue;
        }
        std::optional<schema_dbus_types::DBusValue> dbusValue =
            schema_dbus_types::toDBusValue(*dbusType, value);
        if (!dbusValue)
        {
            lg2::error(
                "{INTF} property {KEY} value {VALUE} cannot be published as {DBUS_TYPE}",
                "INTF", interface, "KEY", key, "VALUE", value.dump(),
                "DBUS_TYPE", *dbusType);
            return std::nullopt;
        }
        values.emplace(key, std::move(*dbusValue));
    }
    return values;
}

// adds simple json types to interface's properties
void EMDBusInterface::populateInterfaceFromJson(
    SystemConfiguration& systemConfiguration, const ConfigPointer& configPtr,
    std::shared_ptr<sdbusplus::asio::dbus_interface>& iface,
    const nlohmann::json::object_t& dict,
    std::optional<std::string_view> schemaInterface,
    sdbusplus::asio::PropertyPermission permission)
{
    // Leave out the whole interface if a property cannot be published as the
    // type its schema names, so that consumers never see the interface with a
    // property missing or of the wrong type.
    std::optional<SchemaTypedValues> dbusValues =
        schemaInterface ? convertSchemaTypes(*schemaInterface, dict)
                        : SchemaTypedValues{};
    if (!dbusValues)
    {
        lg2::error("Leaving out {INTF} at {PATH}", "INTF",
                   iface->get_interface_name(), "PATH",
                   iface->get_object_path());
        return;
    }

    // Only the three of a record itself select it, not ones of the same name
    // in an object below it.
    const bool isRecord = configPtr.exposesIndex.has_value() &&
                          !configPtr.propertyName.has_value();
    for (const auto& [key, value] : dict)
    {
        const bool selector =
            isRecord && (key == "Type" || key == "Bus" || key == "Address");
        std::optional<OverrideInput> input;
        if (selector && writeInput)
        {
            input = OverrideInput::selector;
        }
        else if (isRecord && writeInput && schemaInterface &&
                 value.is_array() &&
                 schemaDBusTypes.refersToSensors(*schemaInterface, key))
        {
            if (value.empty() &&
                systemConfiguration.at(configPtr.boardId)
                    .clearedReferences.contains({*configPtr.exposesIndex, key}))
            {
                dbusValues->try_emplace(key, std::vector<std::string>{});
            }
            input = OverrideInput::reference;
        }
        const PropertyWrite write = [this, &systemConfiguration,
                                     input](const ConfigPointer& target,
                                            const nlohmann::json& proposed) {
            if (!validateProperty(target, proposed, systemConfiguration,
                                  schemaDirectory))
            {
                return false;
            }
            if (input)
            {
                return writeInput(*input, target, proposed);
            }
            return writeProperty(target, proposed, systemConfiguration,
                                 configCache);
        };
        auto dbusValue = dbusValues->find(key);
        if (dbusValue != dbusValues->end())
        {
            std::visit(
                [&](const auto& publishedValue) {
                    addProperty(key, publishedValue, iface.get(), configPtr,
                                permission, write);
                },
                dbusValue->second);
            continue;
        }

        auto type = value.type();
        if (value.type() == nlohmann::json::value_t::array)
        {
            if (value.empty())
            {
                continue;
            }
            type = value[0].type();
            if (!checkArrayElementsSameType(value))
            {
                lg2::error("dbus format error {VALUE}", "VALUE", value);
                continue;
            }
        }
        if (type == nlohmann::json::value_t::object)
        {
            continue; // handled elsewhere
        }

        populateInterfacePropertyFromJson(configPtr, key, value, type, iface,
                                          permission, write);
    }
    if (permission == sdbusplus::asio::PropertyPermission::readWrite)
    {
        createDeleteObjectMethod(configPtr, iface, systemConfiguration);
    }
    tryIfaceInitialize(iface);
}

// @brief: throws on error
static void addObjectRuntimeValidateJson(
    const nlohmann::json& newData, const std::filesystem::path& schemaDirectory,
    const std::string& name, const std::string& type)
{
    bool valid = false;
    try
    {
        const config_validation::Validator validator(schemaDirectory,
                                                     exposesSchema);
        valid = validator.validate(newData);
    }
    catch (const std::exception& e)
    {
        lg2::error("Cannot validate {NAME} of type {TYPE} for AddObject: {ERR}",
                   "NAME", name, "TYPE", type, "ERR", e);
        throw Failed("METHOD", "AddObject", "DETAILS",
                     "Schema cannot be used to validate");
    }

    if (!valid)
    {
        throw std::invalid_argument("Data does not match schema");
    }
}

void EMDBusInterface::addObject(
    const std::flat_map<std::string, JsonVariantType, std::less<>>& data,
    SystemConfiguration& systemConfiguration, const std::string& boardId,
    const sdbusplus::object_path& path, const std::string& board)
{
    // this will throw invalid-argument to sdbusplus if invalid json
    nlohmann::json::object_t newData{};
    for (const auto& item : data)
    {
        nlohmann::json& newJson = newData[item.first];
        std::visit(
            [&newJson](auto&& val) {
                newJson = std::forward<decltype(val)>(val);
            },
            item.second);
    }

    addObjectJson(newData, systemConfiguration, boardId, path, board);
}

// Reuses the first deleted slot or appends; returns its index.
static size_t insertIntoExposes(
    std::vector<ExposesRecord>& exposes, const std::string& name,
    const std::string& type, const nlohmann::json& newData,
    const std::filesystem::path& schemaDirectory)
{
    bool foundDeleted = false;
    size_t lastIndex = 0;
    for (const ExposesRecord& record : exposes)
    {
        if (record.deleted())
        {
            foundDeleted = true;
            continue;
        }

        const std::string* recordName = record.name();
        const std::string* recordType = record.type();
        if (recordName != nullptr && *recordName == name &&
            recordType != nullptr && *recordType == type)
        {
            throw std::invalid_argument("Field already in JSON, not adding");
        }

        if (foundDeleted)
        {
            continue;
        }

        lastIndex++;
    }

    addObjectRuntimeValidateJson(newData, schemaDirectory, name, type);

    if (foundDeleted)
    {
        exposes.at(lastIndex) =
            ExposesRecord(newData.get<nlohmann::json::object_t>());
    }
    else
    {
        exposes.emplace_back(newData.get<nlohmann::json::object_t>());
    }

    return lastIndex;
}

void EMDBusInterface::addObjectJson(
    const nlohmann::json::object_t& newData,
    SystemConfiguration& systemConfiguration, const std::string& boardId,
    const sdbusplus::object_path& path, const std::string& board)
{
    EMConfig& base = systemConfiguration.at(boardId);
    auto findName = newData.find("Name");
    auto findType = newData.find("Type");
    if (findName == newData.end() || findType == newData.end())
    {
        throw std::invalid_argument("AddObject missing Name or Type");
    }
    const std::string* type = findType->second.get_ptr<const std::string*>();
    const std::string* name = findName->second.get_ptr<const std::string*>();
    if (type == nullptr || name == nullptr)
    {
        throw std::invalid_argument("Type and Name must be a string.");
    }

    const std::string recordIface = schema_dbus_types::recordInterface(*type);

    // Checked before the record is stored, so that a record that could not
    // be published is rejected rather than saved and then left out.
    if (!convertSchemaTypes(recordIface, newData))
    {
        throw std::invalid_argument(
            "A property cannot be published as the D-Bus type its schema names");
    }

    size_t lastIndex = 0;
    try
    {
        lastIndex = insertIntoExposes(base.exposesRecords, *name, *type,
                                      newData, schemaDirectory);
    }
    catch (const Failed&)
    {
        // Avoid logging the same schema failure twice.
        throw;
    }
    catch (const std::exception& e)
    {
        lg2::error("Failed to add {NAME} of type {TYPE} to Exposes: {ERR}",
                   "NAME", *name, "TYPE", *type, "ERR", e);
        throw;
    }
    base.addedAtRuntime.insert(lastIndex);
    if (recordsChanged)
    {
        recordsChanged(&base.exposesRecords.at(lastIndex).json);
    }

    if (!configCache.writeJsonFiles(systemConfiguration))
    {
        lg2::error("Error writing json files");
    }

    // Published as stored and not as given, since recordsChanged may have set
    // values in the record, its name among them.
    const nlohmann::json::object_t& stored =
        base.exposesRecords.at(lastIndex).json;
    std::string dbusName = dbus_util::sanitizeForDBusPathSegment(
        stored.at("Name").get<std::string>());

    std::shared_ptr<sdbusplus::asio::dbus_interface> interface =
        createInterface(path / dbusName, recordIface, board, true);
    // permission is read-write, as since we just created it, must be
    // runtime modifiable
    populateInterfaceFromJson(
        systemConfiguration, ConfigPointer(boardId, lastIndex), interface,
        stored, recordIface, sdbusplus::asio::PropertyPermission::readWrite);

    if (interface->is_initialized())
    {
        addConfigObject(path / dbusName, board);
    }
}

void EMDBusInterface::createAddObjectMethod(
    const std::string& boardId, const sdbusplus::object_path& path,
    SystemConfiguration& systemConfiguration, const std::string& board)
{
    // A platform's records describe how its boards are connected, which only
    // its configuration file can say.
    auto config = systemConfiguration.find(boardId);
    if (config != systemConfiguration.end() &&
        config->second.type == "Platform")
    {
        return;
    }

    std::shared_ptr<sdbusplus::asio::dbus_interface> iface =
        createInterface(path, "xyz.openbmc_project.AddObject", board);

    iface->register_method(
        "AddObject",
        [&systemConfiguration, boardId, path{std::string(path)},
         board{std::string(board)},
         this](const std::flat_map<std::string, JsonVariantType, std::less<>>&
                   data) {
            addObject(data, systemConfiguration, boardId, path, board);
        });
    tryIfaceInitialize(iface);
}

std::vector<std::weak_ptr<sdbusplus::asio::dbus_interface>>&
    EMDBusInterface::getDeviceInterfaces(const EMConfig& device)
{
    return inventory[device.name];
}

void EMDBusInterface::removeDeviceInterfaces(const EMConfig& device)
{
    auto& ifaces = getDeviceInterfaces(device);
    for (auto& iface : ifaces)
    {
        auto sharedPtr = iface.lock();
        if (!!sharedPtr)
        {
            objServer.remove_interface(sharedPtr);
        }
    }

    ifaces.clear();
    pruneConfigObjects();
}

} // namespace dbus_interface
