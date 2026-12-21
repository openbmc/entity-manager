// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation

#include "fru_device.hpp"

#include "../utils.hpp"
#include "block_list.hpp"
#include "fru_utils.hpp"
#include "i2c.hpp"
#include "neard_dbus.hpp"
#include "nfc.hpp"
#include "sysfs.hpp"

#include <fcntl.h>
#include <sys/ioctl.h>

#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <org/freedesktop/DBus/Error/event.hpp>
#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/asio/object_server.hpp>

#include <array>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <flat_map>
#include <flat_set>
#include <fstream>
#include <functional>
#include <future>
#include <iomanip>
#include <limits>
#include <map>
#include <optional>
#include <ranges>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

extern "C"
{
#include <i2c/smbus.h>
#include <linux/i2c-dev.h>
}

using Failed = sdbusplus::error::org::freedesktop::d_bus::Error::Failed;

namespace fs = std::filesystem;
constexpr size_t maxFruSize = 512;
constexpr size_t busTimeoutSeconds = 10;

const static constexpr uint32_t baseboardFruBus = 0;
const static constexpr uint8_t baseboardFruAddress = 0;
const static constexpr char* baseboardFruLocation =
    "/etc/fru/baseboard.fru.bin";

// TODO Refactor these to not be globals
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
static DBusIntfMap foundDevices;

template <typename Predicate>
static void pruneFoundDevices(sdbusplus::asio::object_server& objServer,
                              Predicate&& shouldRemove)
{
    for (auto it = foundDevices.begin(); it != foundDevices.end();)
    {
        if (shouldRemove(it->first))
        {
            objServer.remove_interface(it->second);
            it = foundDevices.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

static std::flat_map<size_t, std::flat_set<size_t>> failedAddresses;
static std::flat_map<size_t, std::flat_set<size_t>> fruAddresses;

boost::asio::io_context io;
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

bool updateFruProperty(const std::string& propertyValue, uint32_t bus,
                       uint32_t address, const std::string& propertyName,
                       FruDetails& fruDetails,
                       sdbusplus::asio::object_server& objServer);

int busStrToInt(const std::string_view busName)
{
    auto findBus = busName.rfind('-');
    if (findBus == std::string::npos)
    {
        return -1;
    }
    std::string_view num = busName.substr(findBus + 1);
    int val = 0;
    bool fullMatch = false;
    fromCharsWrapper(num, val, fullMatch);
    return val;
}

static void makeProbeInterface(
    size_t bus, size_t address, sdbusplus::asio::object_server& objServer,
    std::set<std::pair<size_t, size_t>>* probedDevices = nullptr)
{
    if (isMuxBus(bus))
    {
        return; // the mux buses are random, no need to publish
    }
    if (probedDevices != nullptr)
    {
        probedDevices->emplace(bus, address);
    }
    if (foundDevices.contains(std::make_pair(bus, address)))
    {
        return; // already added
    }
    foundDevices.emplace(std::make_pair(bus, address),
                         createProbeInterface(bus, address, objServer));
}

static int getBusFRUsCallback(
    int file, int first, int last, int bus,
    const std::shared_ptr<DeviceMap>& devices, const bool powerIsOn,
    const std::set<size_t>& addressBlocklist,
    sdbusplus::asio::object_server& objServer,
    std::set<std::pair<size_t, size_t>>* probedDevices = nullptr)
{
    // NOTE: When reading the devices raw on the bus, it can interfere with
    // the driver's ability to operate, therefore read eeproms first before
    // scanning for devices without drivers. Several experiments were run
    // and it was determined that if there were any devices on the bus
    // before the eeprom was hit and read, the eeprom driver wouldn't open
    // while the bus device was open. An experiment was not performed to see
    // if this issue was resolved if the i2c bus device was closed, but
    // hexdumps of the eeprom later were successful.

    // Scan for i2c eeproms loaded on this bus.
    std::set<size_t> skipList = findI2CEeproms(bus, devices);
    std::flat_set<size_t>& failedItems = failedAddresses[bus];
    std::flat_set<size_t>& foundItems = fruAddresses[bus];
    foundItems.clear();

    skipList.insert_range(addressBlocklist);

    auto busFind = busBlocklist.find(bus);
    if (busFind != busBlocklist.end())
    {
        const auto& optMap = busFind->second;
        if (optMap != std::nullopt)
        {
            for (const auto& address : *optMap)
            {
                skipList.insert(address);
            }
        }
    }

    std::flat_set<size_t>* rootFailures = nullptr;
    int rootBus = getRootBus(bus);

    if (rootBus >= 0)
    {
        auto rootBusFind = busBlocklist.find(rootBus);
        if (rootBusFind != busBlocklist.end())
        {
            const auto& optMap = rootBusFind->second;
            if (optMap != std::nullopt)
            {
                for (const auto& rootAddress : *optMap)
                {
                    skipList.insert(rootAddress);
                }
            }
        }
        rootFailures = &(failedAddresses[rootBus]);
        foundItems = fruAddresses[rootBus];
    }

    constexpr int startSkipTargetAddr = 0;
    constexpr int endSkipTargetAddr = 12;

    for (int ii = first; ii <= last; ii++)
    {
        if (foundItems.contains(ii))
        {
            continue;
        }
        if (skipList.contains(ii))
        {
            continue;
        }
        // skipping since no device is present in this range
        if (ii >= startSkipTargetAddr && ii <= endSkipTargetAddr)
        {
            continue;
        }
        if (!i2cProbeDevice(file, bus, ii))
        {
            continue;
        }

        makeProbeInterface(bus, ii, objServer, probedDevices);

        if (failedItems.contains(ii))
        {
            // if we failed to read it once, unlikely we can read it later
            continue;
        }

        if (rootFailures != nullptr)
        {
            if (rootFailures->contains(ii))
            {
                continue;
            }
        }

        /* Check for Device type if it is 8 bit or 16 bit */
        std::optional<bool> is16Bit = isDevice16Bit(file, ii);
        if (!is16Bit.has_value())
        {
            lg2::error("failed to read bus {BUS} address {ADDR}", "BUS", bus,
                       "ADDR", ii);
            if (powerIsOn)
            {
                failedItems.insert(ii);
            }
            continue;
        }
        bool is16BitBool{*is16Bit};

        auto readFunc = [is16BitBool, file,
                         ii](off_t offset, size_t length, uint8_t* outbuf) {
            return readI2CData(is16BitBool, false, file, ii, offset, length,
                               outbuf);
        };
        FRUReader reader(std::move(readFunc));
        std::string errorMessage =
            "bus " + std::to_string(bus) + " address " + std::to_string(ii);
        std::pair<std::vector<uint8_t>, bool> pair =
            readFRUContents(reader, errorMessage);
        const bool foundHeader = pair.second;

        if (!foundHeader && !is16BitBool)
        {
            // certain FRU eeproms require bytewise reading.
            // otherwise garbage is read. e.g. SuperMicro PWS 920P-SQ

            auto readFunc = [is16BitBool, file,
                             ii](off_t offset, size_t length, uint8_t* outbuf) {
                return readI2CData(is16BitBool, true, file, ii, offset, length,
                                   outbuf);
            };
            FRUReader readerBytewise(std::move(readFunc));
            pair = readFRUContents(readerBytewise, errorMessage);
        }

        if (pair.first.empty())
        {
            continue;
        }

        devices->emplace(ii, pair.first);
        fruAddresses[bus].insert(ii);
    }
    return 1;
}

int getBusFRUs(int file, int first, int last, int bus,
               std::shared_ptr<DeviceMap> devices, const bool& powerIsOn,
               const std::set<size_t>& addressBlocklist,
               sdbusplus::asio::object_server& objServer,
               std::set<std::pair<size_t, size_t>>* probedDevices = nullptr)
{
    std::future<int> future = std::async(std::launch::async, [&]() {
        return getBusFRUsCallback(file, first, last, bus, devices, powerIsOn,
                                  addressBlocklist, objServer, probedDevices);
    });
    std::future_status status =
        future.wait_for(std::chrono::seconds(busTimeoutSeconds));
    if (status == std::future_status::timeout)
    {
        lg2::error("Error reading bus {BUS}", "BUS", bus);
        if (powerIsOn)
        {
            busBlocklist[bus] = std::nullopt;
        }
        closeI2CBus(file);
        return -1;
    }

    closeI2CBus(file);
    return future.get();
}

static void findI2CDevices(
    const std::vector<fs::path>& i2cBuses, BusMap& busmap,
    const bool& powerIsOn, const std::set<size_t>& addressBlocklist,
    sdbusplus::asio::object_server& objServer,
    std::set<std::pair<size_t, size_t>>* probedDevices = nullptr)
{
    for (const auto& i2cBus : i2cBuses)
    {
        int bus = busStrToInt(i2cBus.string());

        if (bus < 0)
        {
            lg2::error("Cannot translate {BUS} to int", "BUS", i2cBus);
            continue;
        }
        auto busFind = busBlocklist.find(bus);
        if (busFind != busBlocklist.end())
        {
            if (busFind->second == std::nullopt)
            {
                continue; // Skip blocked buses.
            }
        }
        int rootBus = getRootBus(bus);
        auto rootBusFind = busBlocklist.find(rootBus);
        if (rootBusFind != busBlocklist.end())
        {
            if (rootBusFind->second == std::nullopt)
            {
                continue;
            }
        }

        int file = openI2CBus(i2cBus, bus);
        if (file < 0)
        {
            continue;
        }
        auto& device = busmap[bus];
        device = std::make_shared<DeviceMap>();

        //  i2cdetect by default uses the range 0x03 to 0x77, as
        //  this is  what we have tested with, use this range. Could be
        //  changed in future.
        lg2::debug("Scanning bus {BUS}", "BUS", bus);

        // fd is closed in this function in case the bus locks up
        getBusFRUs(file, 0x03, 0x77, bus, device, powerIsOn, addressBlocklist,
                   objServer, probedDevices);

        lg2::debug("Done scanning bus {BUS}", "BUS", bus);
    }
}

void addFruObjectToDbus(std::vector<uint8_t>& device, FruDetails& fruDetails,
                        uint32_t bus, uint32_t address,
                        sdbusplus::asio::object_server& objServer)
{
    std::flat_map<std::string, std::string, std::less<>> formattedFRU;

    std::optional<std::string> optionalProductName = getProductName(
        device, formattedFRU, bus, address, fruDetails.unknownBusObjectCount);
    if (!optionalProductName)
    {
        lg2::error("getProductName failed. product name is empty.");
        return;
    }

    std::string productName =
        "/xyz/openbmc_project/FruDevice/" + optionalProductName.value();

    std::optional<int> index =
        findIndexForFRU(fruDetails.dbusInterfaceMap, productName);
    if (index.has_value())
    {
        productName += '_';
        productName += std::to_string(++(*index));
    }

    std::shared_ptr<sdbusplus::asio::dbus_interface> iface =
        objServer.add_interface(productName, "xyz.openbmc_project.FruDevice");
    fruDetails.dbusInterfaceMap[std::pair<size_t, size_t>(bus, address)] =
        iface;
    fruDetails.publishedFru[std::pair<size_t, size_t>(bus, address)] = device;

    if (ENABLE_FRU_UPDATE_PROPERTY)
    {
        iface->register_method(
            "UpdateFruField",
            [bus, address, &fruDetails, &objServer](
                const std::string& fieldName, const std::string& fieldValue) {
                // Update the property
                if (!updateFruProperty(fieldValue, bus, address, fieldName,
                                       fruDetails, objServer))
                {
                    lg2::debug(
                        "Failed to Add Field: Name = {NAME}, Value = {VALUE}",
                        "NAME", fieldName, "VALUE", fieldValue);
                    return false;
                }

                return true;
            });
    }

    for (auto property : formattedFRU)
    {
        property.second = sanitizeFruString(property.second);
        if (property.second.empty())
        {
            continue;
        }
        std::string key = sanitizeFruString(property.first);

        // Allow FRU field update if ENABLE_FRU_UPDATE_PROPERTY is set.
        if (isFieldEditable(property.first))
        {
            std::string propertyName = property.first;
            iface->register_property(
                key, property.second + '\0',
                [bus, address, propertyName, &fruDetails,
                 &objServer](const std::string& req, std::string& resp) {
                    if (strcmp(req.c_str(), resp.c_str()) != 0)
                    {
                        // call the method which will update
                        if (updateFruProperty(req, bus, address, propertyName,
                                              fruDetails, objServer))
                        {
                            resp = req;
                        }
                        else
                        {
                            throw std::invalid_argument(
                                "FRU property update failed.");
                        }
                    }
                    return 1;
                });
        }
        else if (!iface->register_property(key, property.second + '\0'))
        {
            lg2::error("illegal key: {KEY}", "KEY", key);
        }
        lg2::debug("parsed FRU property: {FIRST}: {SECOND}", "FIRST",
                   property.first, "SECOND", property.second);
    }

    // baseboard will be 0, 0
    iface->register_property("BUS", bus);
    iface->register_property("ADDRESS", address);

    iface->initialize();
}

static bool readBaseboardFRU(std::vector<uint8_t>& baseboardFRU)
{
    // try to read baseboard fru from file
    std::ifstream baseboardFRUFile(baseboardFruLocation, std::ios::binary);
    if (baseboardFRUFile.good())
    {
        baseboardFRUFile.seekg(0, std::ios_base::end);
        size_t fileSize = static_cast<size_t>(baseboardFRUFile.tellg());
        baseboardFRU.resize(fileSize);
        baseboardFRUFile.seekg(0, std::ios_base::beg);
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        char* charOffset = reinterpret_cast<char*>(baseboardFRU.data());
        baseboardFRUFile.read(charOffset, fileSize);
    }
    else
    {
        return false;
    }
    return true;
}

bool writeFruByteData(bool is16Bit, int file, uint8_t address, uint16_t index,
                      uint8_t byteData)
{
    if (is16Bit)
    {
        // if uses 16-bit addressing we need to use ioctl as smbus commands
        // are not supported
        struct i2c_rdwr_ioctl_data messagesData = {};
        std::array<struct i2c_msg, 1> messages{};
        std::array<uint8_t, 3> writeBuffer{};

        uint8_t indexH = index >> 8;
        uint8_t indexL = index & 0xFF;

        writeBuffer[0] = indexH;
        writeBuffer[1] = indexL;
        writeBuffer[2] = byteData;

        messages[0].flags = 0;
        messages[0].len = writeBuffer.size();
        messages[0].buf = writeBuffer.data();
        messages[0].addr = address;

        messagesData.msgs = messages.data();
        messagesData.nmsgs = 1;

        return ioctl(file, I2C_RDWR, &messagesData) >= 0;
    }
    // if 8-bit addressing
    return i2c_smbus_write_byte_data(file, static_cast<uint8_t>(index),
                                     byteData) == 0;
}

bool writeFRU(uint8_t bus, uint8_t address, const std::vector<uint8_t>& fru)
{
    std::flat_map<std::string, std::string, std::less<>> tmp;
    if (fru.size() > maxFruSize)
    {
        lg2::error("Invalid fru.size() during writeFRU");
        return false;
    }
    // verify legal fru by running it through fru parsing logic
    if (formatIPMIFRU(fru, tmp) != resCodes::resOK)
    {
        lg2::error("Invalid fru format during writeFRU");
        return false;
    }
    // baseboard fru
    if (bus == baseboardFruBus && address == baseboardFruAddress)
    {
        std::ofstream file(baseboardFruLocation, std::ios_base::binary);
        if (!file.good())
        {
            lg2::error("Error opening file {PATH}", "PATH",
                       baseboardFruLocation);
            throw Failed("METHOD", "WriteFru", "DETAILS",
                         "Failed to open baseboard FRU file");
            return false;
        }
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
        const char* charOffset = reinterpret_cast<const char*>(fru.data());
        file.write(charOffset, fru.size());
        return file.good();
    }

    if (hasEepromFile(bus, address))
    {
        auto path = getEepromPath(bus, address);
        off_t offset = 0;

        int eeprom = open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (eeprom < 0)
        {
            lg2::error("unable to open i2c device {PATH}", "PATH", path);
            throw Failed("METHOD", "WriteFru", "DETAILS",
                         "Failed to open EEPROM device");
            return false;
        }

        std::string errorMessage = "eeprom at " + std::to_string(bus) +
                                   " address " + std::to_string(address);
        auto readFunc = [eeprom](off_t offset, size_t length, uint8_t* outbuf) {
            return readFromEeprom(eeprom, offset, length, outbuf);
        };
        FRUReader reader(std::move(readFunc));

        auto sections = findFRUHeader(reader, errorMessage, 0);
        if (!sections)
        {
            offset = 0;
        }
        else
        {
            offset = sections->IpmiFruOffset;
        }

        if (lseek(eeprom, offset, SEEK_SET) < 0)
        {
            lg2::error("Unable to seek to offset {OFFSET} in device: {PATH}",
                       "OFFSET", offset, "PATH", path);
            close(eeprom);
            throw Failed("METHOD", "WriteFru", "DETAILS",
                         "Failed to seek in EEPROM device");
        }

        ssize_t writtenBytes = write(eeprom, fru.data(), fru.size());
        if (writtenBytes < 0)
        {
            lg2::error("unable to write to i2c device {PATH}", "PATH", path);
            close(eeprom);
            throw Failed("METHOD", "WriteFru", "DETAILS",
                         "Failed to write to EEPROM device");
            return false;
        }

        close(eeprom);
        return true;
    }

    std::string i2cBus = "/dev/i2c-" + std::to_string(bus);

    int file = open(i2cBus.c_str(), O_RDWR | O_CLOEXEC);
    if (file < 0)
    {
        lg2::error("unable to open i2c device {PATH}", "PATH", i2cBus);
        throw Failed("METHOD", "WriteFru", "DETAILS",
                     "Failed to open I2C device");
        return false;
    }
    if (ioctl(file, I2C_SLAVE_FORCE, address) < 0)
    {
        lg2::error("unable to set device address");
        close(file);
        throw Failed("METHOD", "WriteFru", "DETAILS",
                     "Failed to set I2C device address");
        return false;
    }

    std::optional<bool> is16Bit = isDevice16Bit(file, address);
    if (!is16Bit.has_value())
    {
        lg2::error("failed to detect if device is 8 or 16 bits");
        close(file);
        return false;
    }

    constexpr const size_t retryMax = 2;
    uint16_t index = 0;
    size_t retries = retryMax;
    uint8_t currentAddress = address;
    while (index < fru.size())
    {
        EepromByteLocation location =
            getEepromByteLocation(*is16Bit, address, index);
        if (location.address != currentAddress)
        {
            if (ioctl(file, I2C_SLAVE_FORCE, location.address) < 0)
            {
                lg2::error("unable to set device address");
                close(file);
                throw Failed("METHOD", "WriteFru", "DETAILS",
                             "Failed to set I2C device address");
                return false;
            }
            currentAddress = location.address;
        }

        if (writeFruByteData(*is16Bit, file, location.address, location.offset,
                             fru[index]))
        {
            retries = retryMax;
            index++;
        }
        else
        {
            if ((retries--) == 0U)
            {
                lg2::error("error writing fru: {ERR}", "ERR", strerror(errno));
                close(file);
                throw Failed("METHOD", "WriteFru", "DETAILS",
                             "Failed to write FRU data");
                return false;
            }
        }

        // most eeproms require 5-10ms between writes
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    close(file);
    return true;
}

using PendingRemoveList =
    std::vector<std::shared_ptr<sdbusplus::asio::dbus_interface>>;
struct PendingAdd
{
    std::vector<uint8_t> device;
    uint16_t busNum;
    uint8_t address;
};
using PendingAddList = std::vector<PendingAdd>;

static void clearDBusInterfacesForBus(
    uint16_t busNum, const std::set<uint8_t>& skipAddresses,
    FruDetails& fruDetails, PendingRemoveList& pendingRemove)
{
    for (auto busIface = fruDetails.dbusInterfaceMap.begin();
         busIface != fruDetails.dbusInterfaceMap.end();)
    {
        const auto key = busIface->first;
        const auto ifaceBus = key.first;
        const auto ifaceAddress = key.second;

        if (ifaceBus == static_cast<size_t>(busNum) &&
            !(skipAddresses.contains(ifaceAddress)))
        {
            pendingRemove.emplace_back(busIface->second);
            fruDetails.publishedFru.erase(key);
            busIface = fruDetails.dbusInterfaceMap.erase(busIface);
        }
        else
        {
            busIface++;
        }
    }
}

static void publishFruOnBusAddress(
    std::vector<uint8_t>& device, uint16_t busNum, uint8_t address,
    FruDetails& fruDetails, PendingRemoveList& pendingRemove,
    PendingAddList& pendingAdd)
{
    const std::pair<size_t, size_t> key = {busNum, address};

    // Skip republishing when the FRU contents are unchanged, to avoid an
    // InterfacesRemoved/InterfacesAdded churn that consumers (e.g.
    // EntityManager) may react to by tearing down and recreating inventory.
    auto cached = fruDetails.publishedFru.find(key);
    if (cached != fruDetails.publishedFru.end() && cached->second == device)
    {
        return;
    }

    // clear our interface here if there is any
    auto iface = fruDetails.dbusInterfaceMap.find(key);

    if (iface != fruDetails.dbusInterfaceMap.end())
    {
        pendingRemove.emplace_back(iface->second);
        fruDetails.publishedFru.erase(key);
        fruDetails.dbusInterfaceMap.erase(iface);
    }

    pendingAdd.emplace_back(PendingAdd{device, busNum, address});
}

static void publishFrusOnBusCommon(
    BusMap& busmap, uint16_t busNum, FruDetails& fruDetails,
    PendingRemoveList& pendingRemove, PendingAddList& pendingAdd)
{
    auto it = busmap.find(busNum);

    std::set<uint8_t> addressesCovered = {};

    if (it != busmap.end())
    {
        addressesCovered =
            std::ranges::to<std::set<uint8_t>>(std::views::keys(*(it->second)));
    }

    // clear interfaces for all other addresses on this bus which do not
    // get republished
    clearDBusInterfacesForBus(busNum, addressesCovered, fruDetails,
                              pendingRemove);

    if (it == busmap.end())
    {
        return;
    }

    for (const auto& entry : *(it->second))
    {
        publishFruOnBusAddress(entry.second, busNum, entry.first, fruDetails,
                               pendingRemove, pendingAdd);
    }
}

static void publishFrusOnBus(
    BusMap& busmap, uint16_t busNum, FruDetails& fruDetails,
    PendingRemoveList& pendingRemove, PendingAddList& pendingAdd)
{
    if (busNum == baseboardFruBus)
    {
        std::vector<uint8_t> baseboardFRU;
        if (readBaseboardFRU(baseboardFRU))
        {
            // If no device on i2c bus 0, the insertion will happen.
            auto bus0 = busmap.try_emplace(baseboardFruBus,
                                           std::make_shared<DeviceMap>());
            bus0.first->second->insert_or_assign(baseboardFruAddress,
                                                 baseboardFRU);
        }
    }

    publishFrusOnBusCommon(busmap, busNum, fruDetails, pendingRemove,
                           pendingAdd);
}

// @returns all buses which still exist after i2c bus re-scan
// and cannot be pruned
static std::set<uint16_t> getCoveredBuses(const BusMap& busmap)
{
    // baseboard FRU feature reads from file and should not have
    // its bus pruned based on i2c scan
    std::set<uint16_t> busesCovered = {baseboardFruBus};

    busesCovered.insert_range(std::views::keys(busmap));

    return busesCovered;
}

static void applyPendingAddRemoveLists(
    PendingRemoveList& pendingRemove, PendingAddList& pendingAdd,
    FruDetails& fruDetails, sdbusplus::asio::object_server& objServer)
{
    for (auto& iface : pendingRemove)
    {
        objServer.remove_interface(iface);
    }
    pendingRemove.clear();

    for (auto& add : pendingAdd)
    {
        addFruObjectToDbus(add.device, fruDetails,
                           static_cast<uint32_t>(add.busNum), add.address,
                           objServer);
    }
}

static void publishAllFrus(BusMap& busmap, FruDetails& fruDetails,
                           sdbusplus::asio::object_server& objServer)
{
    fruDetails.unknownBusObjectCount = 0;

    PendingRemoveList pendingRemove;
    PendingAddList pendingAdd;

    const std::set<uint16_t> busesCovered = getCoveredBuses(busmap);

    // clear all interfaces on buses which are not republished
    for (auto busIface = fruDetails.dbusInterfaceMap.begin();
         busIface != fruDetails.dbusInterfaceMap.end();)
    {
        const auto key = busIface->first;
        const auto ifaceBus = key.first;

        if (!(busesCovered.contains(ifaceBus)) && !isNfcFru(ifaceBus))
        {
            pendingRemove.emplace_back(busIface->second);
            fruDetails.publishedFru.erase(key);
            busIface = fruDetails.dbusInterfaceMap.erase(busIface);
        }
        else
        {
            busIface++;
        }
    }

    // make sure baseboard fru rescan happens
    publishFrusOnBus(busmap, baseboardFruBus, fruDetails, pendingRemove,
                     pendingAdd);

    for (const auto& entry : busmap)
    {
        // bus 0 was handled above for baseboard fru feature, since
        // it may modify the bus map
        if (entry.first != baseboardFruBus)
        {
            publishFrusOnBus(busmap, entry.first, fruDetails, pendingRemove,
                             pendingAdd);
        }
    }

    applyPendingAddRemoveLists(pendingRemove, pendingAdd, fruDetails,
                               objServer);
}

static void runRescan(const std::vector<fs::path>& i2cBuses, BusMap& busmap,
                      const FruDetails& fruDetails,
                      sdbusplus::asio::object_server& objServer,
                      std::optional<size_t> targetBus = std::nullopt)
{
    std::set<std::pair<size_t, size_t>> probedDevices;
    findI2CDevices(i2cBuses, busmap, fruDetails.powerIsOn,
                   fruDetails.addressBlocklist, objServer, &probedDevices);
    pruneFoundDevices(objServer, [&probedDevices, targetBus](const auto& dev) {
        if (targetBus.has_value() && dev.first != *targetBus)
        {
            return false;
        }
        return !probedDevices.contains(dev);
    });
}

void rescanOneBus(BusMap& busmap, uint16_t busNum, FruDetails& fruDetails,
                  bool dbusCall, sdbusplus::asio::object_server& objServer)
{
    fs::path busPath = fs::path("/dev/i2c-" + std::to_string(busNum));
    if (!i2cBusExists(busNum))
    {
        pruneFoundDevices(objServer, [busNum](const auto& dev) {
            return dev.first == static_cast<size_t>(busNum);
        });
        PendingRemoveList pendingRemove;
        PendingAddList pendingAdd;
        busmap.erase(busNum);
        publishFrusOnBus(busmap, busNum, fruDetails, pendingRemove, pendingAdd);
        applyPendingAddRemoveLists(pendingRemove, pendingAdd, fruDetails,
                                   objServer);

        if (dbusCall)
        {
            lg2::error("Unable to access i2c bus {BUS}", "BUS",
                       static_cast<int>(busNum));
            throw std::invalid_argument("Invalid Bus.");
        }
        return;
    }

    std::vector<fs::path> i2cBuses;
    i2cBuses.emplace_back(busPath);

    runRescan(i2cBuses, busmap, fruDetails, objServer,
              static_cast<size_t>(busNum));
    PendingRemoveList pendingRemove;
    PendingAddList pendingAdd;
    publishFrusOnBus(busmap, busNum, fruDetails, pendingRemove, pendingAdd);
    applyPendingAddRemoveLists(pendingRemove, pendingAdd, fruDetails,
                               objServer);
}

void rescanBussesCallback(BusMap& busmap, FruDetails& fruDetails,
                          sdbusplus::asio::object_server& objServer)
{
    std::vector<fs::path> i2cBuses;

    std::flat_map<size_t, fs::path> busPaths;
    if (!findI2CBusPaths(busPaths))
    {
        lg2::error("unable to find i2c devices");
        return;
    }

    for (const auto& busPath : busPaths)
    {
        i2cBuses.emplace_back(busPath.second);
    }

    busmap.clear();

    runRescan(i2cBuses, busmap, fruDetails, objServer);
    publishAllFrus(busmap, fruDetails, objServer);
}

void rescanBusses(BusMap& busmap, FruDetails& fruDetails,
                  sdbusplus::asio::object_server& objServer)
{
    static boost::asio::steady_timer timer(io);
    timer.expires_after(std::chrono::seconds(1));

    // setup an async wait in case we get flooded with requests
    timer.async_wait([&](const boost::system::error_code& ec) {
        if (ec == boost::asio::error::operation_aborted)
        {
            return;
        }

        if (ec)
        {
            lg2::error("Error in timer: {ERR}", "ERR", ec.message());
            return;
        }

        rescanBussesCallback(busmap, fruDetails, objServer);
    });
}

bool updateFruProperty(const std::string& propertyValue, uint32_t bus,
                       uint32_t address, const std::string& propertyName,
                       FruDetails& fruDetails,
                       sdbusplus::asio::object_server& objServer)
{
    lg2::debug(
        "updateFruProperty called: FieldName = {NAME}, FieldValue = {VALUE}",
        "NAME", propertyName, "VALUE", propertyValue);

    std::vector<uint8_t> fruData;
    if (!getFruData(fruData, bus, address))
    {
        lg2::error("Failure getting FRU Data from bus {BUS}, address {ADDRESS}",
                   "BUS", bus, "ADDRESS", address);
        return false;
    }

    bool success = updateAddProperty(propertyValue, propertyName, fruData);
    if (!success)
    {
        lg2::error(
            "Failed to update the property on bus {BUS}, address {ADDRESS}",
            "BUS", bus, "ADDRESS", address);
        return false;
    }

    if (!writeFRU(static_cast<uint8_t>(bus), static_cast<uint8_t>(address),
                  fruData))
    {
        lg2::error("Failed to write the FRU");
        return false;
    }

    rescanBusses(busMap, fruDetails, objServer);
    return true;
}
