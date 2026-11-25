// SPDX-License-Identifier: Apache-2.0

#include "../entity_manager/power_status_monitor.hpp"
#include "nvme_device.hpp"
#include "nvme_device_utils.hpp"

#include <boost/asio/io_context.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>

#include <memory>
#include <string>

int main(int argc, char** argv)
{
    std::string configPath = nvme::defaultConfigPath;
    if (argc > 1)
    {
        configPath = argv[1];
    }

    boost::asio::io_context io;
    auto systemBus = std::make_shared<sdbusplus::asio::connection>(io);
    sdbusplus::asio::object_server objServer(systemBus);
    systemBus->request_name(nvme::serviceName);

    nvme::NvmeManager manager(io, objServer, configPath);

    auto iface = objServer.add_interface(nvme::managerPath, nvme::managerIntf);
    iface->register_method("ReScan", [&]() { manager.scheduleScanAll(); });
    iface->register_method("ReScanBus", [&](uint16_t bus) {
        manager.scanBus(bus);
    });
    iface->initialize();

    // Only a transition to Running triggers a scan.
    power::PowerStatusMonitor powerStatusMonitor(*systemBus, [&manager]() {
        manager.scheduleScanAll();
    });

    // Initial scan; the current host state is not needed to decide this since
    // a scan always runs at startup.
    manager.scheduleScanAll();

    io.run();
    return 0;
}
