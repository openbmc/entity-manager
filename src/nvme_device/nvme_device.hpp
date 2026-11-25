// SPDX-License-Identifier: Apache-2.0

#pragma once

#include "nvme_device_utils.hpp"

#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <sdbusplus/asio/object_server.hpp>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>

namespace nvme
{

constexpr const char* serviceName = "xyz.openbmc_project.NvmeDevice";
constexpr const char* managerPath = "/xyz/openbmc_project/NvmeDevice";
constexpr const char* managerIntf = "xyz.openbmc_project.NvmeDeviceManager";

class NvmeManager
{
  public:
    NvmeManager(boost::asio::io_context& io,
                sdbusplus::asio::object_server& objServer,
                std::string configPath);

    // Scans are serialized: everything runs on the single io_context thread.
    void scanAll();
    void scanBus(uint16_t bus);

    // Debounce dense requests into a single full scan.
    void scheduleScanAll();

  private:
    struct Device
    {
        ConfigEntry cfg;
        std::optional<DeviceState> state;
        std::shared_ptr<sdbusplus::asio::dbus_interface> iface;
        // What is currently registered on D-Bus.
        Identity publishedId;
        std::map<uint8_t, OcpProperties> publishedOcp;
    };

    ConfigResult loadConfigLogged() const;
    void removeInterface(Device& dev);
    void scanDevice(const ConfigEntry& entry);
    void publish(Device& dev);

    static std::string pathFor(const ConfigEntry& entry);

    sdbusplus::asio::object_server& objServer;
    std::string configPath;
    boost::asio::steady_timer timer;
    std::map<std::string, Device> devices;
};

} // namespace nvme
