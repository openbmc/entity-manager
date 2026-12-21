// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation

#include "../utils.hpp"
#include "block_list.hpp"
#include "fru_device.hpp"
#include "fru_utils.hpp"
#include "nfc.hpp"
#include "sysfs.hpp"

#include <sys/inotify.h>

#include <boost/asio/posix/stream_descriptor.hpp>
#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>
#include <sdbusplus/bus/match.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <flat_map>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace fs = std::filesystem;

constexpr const char* blockListPath = PACKAGE_DIR "block-list.json";
constexpr const char* legacyBlocklistPath = PACKAGE_DIR "blacklist.json";
const static constexpr char* i2CDevLocation = "/dev";

int main()
{
    using namespace sdbusplus::match_rules;

    auto systemBus = std::make_shared<sdbusplus::asio::connection>(io);
    sdbusplus::asio::object_server objServer(systemBus);

    FruDetails fruDetails;
    auto devDir = fs::path("/dev/");
    auto matchString = std::string(R"(i2c-\d+$)");
    std::vector<fs::path> i2cBuses;

    if (!findFiles(devDir, matchString, i2cBuses))
    {
        lg2::error("unable to find i2c devices");
        return 1;
    }

    // check for and load blocklist with initial buses.
    // The modern "block-list.json" is used by default, falling back to
    // the legacy "blacklist.json" only when the modern file is absent.
    // once busBlocklist is moved to be non global,
    // add it here
    fruDetails.addressBlocklist =
        loadBlocklists(blockListPath, legacyBlocklistPath);

    systemBus->request_name("xyz.openbmc_project.FruDevice");

    std::shared_ptr<sdbusplus::asio::dbus_interface> iface =
        objServer.add_interface("/xyz/openbmc_project/FruDevice",
                                "xyz.openbmc_project.FruDeviceManager");

    iface->register_method("ReScan", [&]() {
        rescanBusses(busMap, fruDetails, objServer);
    });

    iface->register_method("ReScanBus", [&](uint16_t bus) {
        rescanOneBus(busMap, bus, fruDetails, true, objServer);
    });

    iface->register_method("GetRawFru", getFRUInfo);

    iface->register_method(
        "WriteFru", [&](const uint16_t bus, const uint8_t address,
                        const std::vector<uint8_t>& data) {
            if (!writeFRU(bus, address, data))
            {
                throw std::invalid_argument("Invalid Arguments.");
                return;
            }
            // schedule rescan on success
            rescanBusses(busMap, fruDetails, objServer);
        });
    iface->initialize();

    std::function<void(sdbusplus::message_t & message)> eventHandler =
        [&](sdbusplus::message_t& message) {
            std::string objectName;
            std::flat_map<std::string, std::variant<std::string, bool, int64_t,
                                                    uint64_t, double>>
                values;
            message.read(objectName, values);
            auto findState = values.find("CurrentHostState");
            if (findState != values.end())
            {
                if (std::get<std::string>(findState->second) ==
                    "xyz.openbmc_project.State.Host.HostState.Running")
                {
                    fruDetails.powerIsOn = true;
                }
            }

            if (fruDetails.powerIsOn)
            {
                rescanBusses(busMap, fruDetails, objServer);
            }
        };

    sdbusplus::match powerMatch = sdbusplus::match(
        static_cast<sdbusplus::bus_t&>(*systemBus),
        "type='signal',interface='org.freedesktop.DBus.Properties',path='/xyz/"
        "openbmc_project/state/"
        "host0',arg0='xyz.openbmc_project.State.Host'",
        eventHandler);

    // Monitor NFC tag add/remove signals and initialize existing NFC tags.
    std::optional<sdbusplus::match> nfcTagAddedMatch;
    std::optional<sdbusplus::match> nfcTagRemovedMatch;
    setupNfcMonitor(systemBus, fruDetails, objServer, nfcTagAddedMatch,
                    nfcTagRemovedMatch);

    std::optional<int> fd =
        createInotifyWatch(i2CDevLocation, IN_CREATE | IN_MOVED_TO | IN_DELETE);
    if (!fd)
    {
        return 1;
    }

    std::array<char, 4096> readBuffer{};
    // monitor for new i2c devices
    boost::asio::posix::stream_descriptor dirWatch(io, *fd);
    std::function<void(const boost::system::error_code, std::size_t)>
        watchI2cBusses = [&](const boost::system::error_code& ec,
                             std::size_t bytesTransferred) {
            if (ec)
            {
                lg2::info("Callback Error {ERR}", "ERR", ec.message());
                return;
            }
            size_t index = 0;
            while ((index + sizeof(inotify_event)) <= bytesTransferred)
            {
                const char* p = &readBuffer[index];
                // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
                const auto* iEvent = reinterpret_cast<const inotify_event*>(p);
                switch (iEvent->mask)
                {
                    case IN_CREATE:
                    case IN_MOVED_TO:
                    case IN_DELETE:
                    {
                        std::string_view name(&iEvent->name[0], iEvent->len);
                        if (name.starts_with("i2c"))
                        {
                            int bus = busStrToInt(name);
                            if (bus < 0)
                            {
                                lg2::error("Could not parse bus {BUS}", "BUS",
                                           name);
                                continue;
                            }
                            int rootBus = getRootBus(bus);
                            if (rootBus >= 0)
                            {
                                rescanOneBus(busMap,
                                             static_cast<uint16_t>(rootBus),
                                             fruDetails, false, objServer);
                            }
                            rescanOneBus(busMap, static_cast<uint16_t>(bus),
                                         fruDetails, false, objServer);
                        }
                    }
                    break;
                    default:
                        break;
                }
                index += sizeof(inotify_event) + iEvent->len;
            }

            dirWatch.async_read_some(boost::asio::buffer(readBuffer),
                                     watchI2cBusses);
        };

    dirWatch.async_read_some(boost::asio::buffer(readBuffer), watchI2cBusses);
    // run the initial scan
    rescanBusses(busMap, fruDetails, objServer);

    io.run();
    return 0;
}
