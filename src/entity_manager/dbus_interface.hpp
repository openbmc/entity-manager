#pragma once

#include "config_cache.hpp"
#include "config_pointer.hpp"
#include "configuration.hpp"
#include "schema_dbus_types.hpp"
#include "system_configuration.hpp"

#include <boost/asio/io_context.hpp>
#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>

#include <cstddef>
#include <flat_map>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dbus_interface
{

using JsonVariantType =
    std::variant<std::vector<std::string>, std::vector<double>, std::string,
                 int64_t, uint64_t, double, int32_t, uint32_t, int16_t,
                 uint16_t, uint8_t, bool>;

// Given the record that AddObject added, since what the owner derived before
// was for the other records, or none after Delete or a reference write.
using RecordsChanged = std::function<void(const nlohmann::json::object_t*)>;

// A selector change needs the old key before the write. A reference change
// can release a name only after the new references are in the record.
using PropertyWrite =
    std::function<bool(const ConfigPointer&, const nlohmann::json&)>;

class EMDBusInterface
{
  public:
    EMDBusInterface(
        boost::asio::io_context& io, sdbusplus::asio::object_server& objServer,
        const std::filesystem::path& schemaDirectory, ConfigCache& configCache,
        RecordsChanged recordsChanged = {}, PropertyWrite selectorWrite = {});

    std::shared_ptr<sdbusplus::asio::dbus_interface> createInterface(
        const sdbusplus::object_path& path, const std::string& interface,
        const std::string& parent, bool checkNull = false);

    std::vector<std::weak_ptr<sdbusplus::asio::dbus_interface>>&
        getDeviceInterfaces(const EMConfig& device);

    void createAddObjectMethod(const std::string& boardId,
                               const sdbusplus::object_path& path,
                               SystemConfiguration& systemConfiguration,
                               const std::string& board);

    // schemaInterface names the interface whose schema types the properties
    // of dict are published as, or is std::nullopt for none.
    void populateInterfaceFromJson(
        SystemConfiguration& systemConfiguration,
        const ConfigPointer& configPtr,
        std::shared_ptr<sdbusplus::asio::dbus_interface>& iface,
        const nlohmann::json::object_t& dict,
        std::optional<std::string_view> schemaInterface,
        sdbusplus::asio::PropertyPermission permission =
            sdbusplus::asio::PropertyPermission::readOnly);

    using SchemaTypedValues =
        std::flat_map<std::string, schema_dbus_types::DBusValue, std::less<>>;

    // The properties of dict, to be published on interface, whose schema
    // names their D-Bus type, converted to it, or std::nullopt with an error
    // logged if one of them cannot be.
    std::optional<SchemaTypedValues> convertSchemaTypes(
        std::string_view interface, const nlohmann::json::object_t& dict) const;

    void createDeleteObjectMethod(
        const ConfigPointer& configPtr,
        const std::shared_ptr<sdbusplus::asio::dbus_interface>& iface,
        SystemConfiguration& systemConfiguration);

    void addConfigObject(const sdbusplus::object_path& path,
                         const std::string& parent);

    // remove a device's interfaces, and forget the objects whose marker
    // went with them
    void removeDeviceInterfaces(const EMConfig& device);

    const schema_dbus_types::SchemaDBusTypes& schemaTypes() const
    {
        return schemaDBusTypes;
    }

  protected:
    void addObject(
        const std::flat_map<std::string, JsonVariantType, std::less<>>& data,
        SystemConfiguration& systemConfiguration, const std::string& boardId,
        const sdbusplus::object_path& path, const std::string& board);

    // @brief: same as 'addObject', but operates on json
    void addObjectJson(const nlohmann::json::object_t& newData,
                       SystemConfiguration& systemConfiguration,
                       const std::string& boardId,
                       const sdbusplus::object_path& path,
                       const std::string& board);

  private:
    void removeConfigObject(const sdbusplus::object_path& path);

    void pruneConfigObjects();

    boost::asio::io_context& io;
    sdbusplus::asio::object_server& objServer;
    ConfigCache& configCache;

    std::flat_map<std::string,
                  std::vector<std::weak_ptr<sdbusplus::asio::dbus_interface>>,
                  std::less<>>
        inventory;

    struct ConfigObjectRecords
    {
        std::weak_ptr<sdbusplus::asio::dbus_interface> iface;
        size_t records = 0;
    };

    // records sharing a Name share one object and its Configuration.Object
    std::map<sdbusplus::object_path, ConfigObjectRecords> configObjects;

    // No scan follows AddObject, Delete or a reference write to update the
    // values that depend on the records.
    const RecordsChanged recordsChanged;

    const PropertyWrite selectorWrite;

    const std::filesystem::path schemaDirectory;

    // The D-Bus types the schemas name for record properties.
    const schema_dbus_types::SchemaDBusTypes schemaDBusTypes;
};

void tryIfaceInitialize(
    std::shared_ptr<sdbusplus::asio::dbus_interface>& iface);

template <typename PropertyType>
void addProperty(
    const std::string& name, const PropertyType& value,
    sdbusplus::asio::dbus_interface* iface,
    SystemConfiguration& systemConfiguration, const ConfigPointer& configPtr,
    sdbusplus::asio::PropertyPermission permission, ConfigCache& configCache,
    const PropertyWrite& propertyWrite = {})
{
    if (permission == sdbusplus::asio::PropertyPermission::readOnly)
    {
        iface->register_property(name, value);
        return;
    }
    iface->register_property(
        name, value,
        [&systemConfiguration, &configCache, configPtr, name,
         propertyWrite](const PropertyType& newVal, PropertyType& val) {
            const ConfigPointer target = configPtr.withName(name);
            if (!(propertyWrite ? propertyWrite(target, newVal)
                                : setJsonFromPointer(target, newVal,
                                                     systemConfiguration)))
            {
                lg2::error("error setting json field");
                return false;
            }
            val = newVal;
            if (!configCache.writeJsonFiles(systemConfiguration))
            {
                lg2::error("error setting json file");
                return false;
            }
            return true;
        });
}

template <typename PropertyType>
void addValueToDBus(const std::string& key, const nlohmann::json& value,
                    sdbusplus::asio::dbus_interface& iface,
                    sdbusplus::asio::PropertyPermission permission,
                    SystemConfiguration& systemConfiguration,
                    const ConfigPointer& configPtr, ConfigCache& configCache,
                    const PropertyWrite& propertyWrite = {})
{
    if (value.is_array())
    {
        std::vector<PropertyType> values;
        for (const auto& element : value)
        {
            const auto* ptr = element.get_ptr<const PropertyType*>();
            if (ptr != nullptr)
            {
                values.emplace_back(*ptr);
            }
        }
        addProperty(key, values, &iface, systemConfiguration, configPtr,
                    permission, configCache, propertyWrite);
    }
    else
    {
        addProperty(key, value.get<PropertyType>(), &iface, systemConfiguration,
                    configPtr, permission, configCache, propertyWrite);
    }
}

} // namespace dbus_interface
