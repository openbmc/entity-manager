// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2026 Quanta Computer Inc.

#include "fru_device/fru_device.hpp"
#include "fru_device/i2c.hpp"
#include "fru_device/sysfs.hpp"

#include <boost/asio/io_context.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>
#include <sdbusplus/bus.hpp>
#include <sdbusplus/bus/match.hpp>
#include <sdbusplus/message.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <flat_map>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "gtest/gtest.h"

namespace
{

struct FakeHardwareState
{
    std::set<uint16_t> buses;
    std::set<std::pair<int, int>> presentDevices;
    std::function<void(int, int)> onProbe;

    void reset()
    {
        buses.clear();
        presentDevices.clear();
        onProbe = nullptr;
    }
};

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
FakeHardwareState fakeHw;

} // namespace

int openI2CBus(const std::filesystem::path&, int bus)
{
    if (!fakeHw.buses.contains(static_cast<uint16_t>(bus)))
    {
        return -1;
    }
    return bus + 100;
}

void closeI2CBus(int) {}

bool i2cProbeDevice(int, int bus, int addr)
{
    if (fakeHw.onProbe)
    {
        fakeHw.onProbe(bus, addr);
    }
    return fakeHw.presentDevices.contains({bus, addr});
}

std::optional<bool> isDevice16Bit(int, uint16_t)
{
    return false;
}

int64_t readI2CData(bool, bool, int, uint16_t, off_t, size_t, uint8_t*)
{
    return -1;
}

std::string getEepromPath(size_t, size_t)
{
    return {};
}

bool hasEepromFile(size_t, size_t)
{
    return false;
}

int64_t readFromEeprom(int, off_t, size_t, uint8_t*)
{
    return -1;
}

int getRootBus(size_t)
{
    return -1;
}

bool isMuxBus(size_t)
{
    return false;
}

bool i2cBusExists(uint16_t busNum)
{
    return fakeHw.buses.contains(busNum);
}

bool findI2CBusPaths(std::flat_map<size_t, std::filesystem::path>& busPaths)
{
    for (uint16_t bus : fakeHw.buses)
    {
        busPaths.emplace(
            bus, std::filesystem::path("/dev/i2c-" + std::to_string(bus)));
    }
    return true;
}

std::set<size_t> findI2CEeproms(int, const std::shared_ptr<DeviceMap>&)
{
    return {};
}

class FruDeviceRescanTest : public ::testing::Test
{
  protected:
    boost::asio::io_context testIo;
    std::shared_ptr<sdbusplus::asio::connection> conn{
        std::make_shared<sdbusplus::asio::connection>(testIo)};
    std::unique_ptr<sdbusplus::asio::object_server> objServer;
    sdbusplus::bus_t monitorBus{sdbusplus::bus::new_default()};
    std::unique_ptr<sdbusplus::bus::match_t> removedMatch;
    std::vector<std::string> removedProbePaths;
    BusMap testBusMap;
    FruDetails fruDetails;

    void SetUp() override
    {
        fakeHw.reset();
        removedProbePaths.clear();
        objServer = std::make_unique<sdbusplus::asio::object_server>(conn);
        removedMatch = std::make_unique<sdbusplus::bus::match_t>(
            monitorBus,
            "type='signal',interface='org.freedesktop.DBus.ObjectManager',"
            "member='InterfacesRemoved'",
            [this](sdbusplus::message_t& msg) {
                sdbusplus::object_path path;
                std::vector<std::string> interfaces;
                msg.read(path, interfaces);
                if (std::ranges::contains(
                        interfaces,
                        "xyz.openbmc_project.Inventory.Item.I2CDevice"))
                {
                    removedProbePaths.push_back(path.str);
                }
            });
    }

    void TearDown() override
    {
        fakeHw.reset();
        rescanBussesCallback(testBusMap, fruDetails, *objServer);
        drainRemovedSignals();
        removedMatch.reset();
        objServer.reset();
    }

    void drainRemovedSignals()
    {
        conn->flush();
        while (monitorBus.process_discard())
        {}
        monitorBus.wait(std::chrono::milliseconds(20));
        while (monitorBus.process_discard())
        {}
    }
};

TEST_F(FruDeviceRescanTest, InterfacesRemainPublishedDuringScanAndPrunedAfter)
{
    fakeHw.buses = {1};
    fakeHw.presentDevices = {{1, 0x50}, {1, 0x51}};

    rescanBussesCallback(testBusMap, fruDetails, *objServer);
    drainRemovedSignals();
    removedProbePaths.clear();

    // Remove 0x51 while keeping 0x50 present for the second scan.
    fakeHw.presentDevices = {{1, 0x50}};
    bool probeSawNoRemovals = false;
    fakeHw.onProbe = [&](int bus, int addr) {
        if (bus == 1 && addr == 0x50)
        {
            drainRemovedSignals();
            probeSawNoRemovals = removedProbePaths.empty();
        }
    };

    rescanBussesCallback(testBusMap, fruDetails, *objServer);
    drainRemovedSignals();

    EXPECT_TRUE(probeSawNoRemovals);
    ASSERT_EQ(removedProbePaths.size(), 1);
    EXPECT_EQ(removedProbePaths[0], "/xyz/openbmc_project/FruDevice/1_81");
}

TEST_F(FruDeviceRescanTest, RescanOneBusOnlyPrunesTargetBus)
{
    fakeHw.buses = {1, 2};
    fakeHw.presentDevices = {{1, 0x50}, {2, 0x50}};

    rescanBussesCallback(testBusMap, fruDetails, *objServer);
    drainRemovedSignals();
    removedProbePaths.clear();

    // Remove (1, 0x50) and rescan only bus 1; bus 2 must remain untouched.
    fakeHw.presentDevices = {{2, 0x50}};
    bool probeSawNoRemovals = false;
    fakeHw.onProbe = [&](int bus, int addr) {
        if (bus == 1 && addr == 0x50)
        {
            drainRemovedSignals();
            probeSawNoRemovals = removedProbePaths.empty();
        }
    };

    rescanOneBus(testBusMap, 1, fruDetails, false, *objServer);
    drainRemovedSignals();

    EXPECT_TRUE(probeSawNoRemovals);
    ASSERT_EQ(removedProbePaths.size(), 1);
    EXPECT_EQ(removedProbePaths[0], "/xyz/openbmc_project/FruDevice/1_80");
}
