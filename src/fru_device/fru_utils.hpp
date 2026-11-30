// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation

#pragma once
#include "fru_reader.hpp"

#include <sdbusplus/asio/object_server.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <cstdint>
#include <cstdio>
#include <flat_map>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
extern "C"
{
// Include for I2C_SMBUS_BLOCK_MAX
#include <linux/i2c.h>
}

constexpr size_t fruBlockSize = 8;

using DeviceMap = std::flat_map<int, std::vector<uint8_t>>;
using BusMap = std::flat_map<int, std::shared_ptr<DeviceMap>>;
// key type: {bus, address}
using DBusIntfMap =
    std::flat_map<std::pair<size_t, size_t>,
                  std::shared_ptr<sdbusplus::asio::dbus_interface>>;

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
inline BusMap busMap;

enum class DecodeState
{
    ok,
    end,
    err,
};

enum class resCodes
{
    resOK,
    resWarn,
    resErr
};

enum class fruAreas
{
    fruAreaInternal = 0,
    fruAreaChassis,
    fruAreaBoard,
    fruAreaProduct,
    fruAreaMultirecord
};

const std::vector<std::string> fruAreaNames = {"INTERNAL", "CHASSIS", "BOARD",
                                               "PRODUCT", "MULTIRECORD"};
const std::vector<std::string> chassisFruAreas = {"PART_NUMBER",
                                                  "SERIAL_NUMBER"};

const std::vector<std::string> boardFruAreas = {
    "MANUFACTURER", "PRODUCT_NAME", "SERIAL_NUMBER", "PART_NUMBER",
    "FRU_VERSION_ID"};

const std::vector<std::string> productFruAreas = {
    "MANUFACTURER",  "PRODUCT_NAME", "PART_NUMBER",   "VERSION",
    "SERIAL_NUMBER", "ASSET_TAG",    "FRU_VERSION_ID"};

const std::string fruCustomFieldName = "INFO_AM";

inline fruAreas operator++(fruAreas& x)
{
    return x = static_cast<fruAreas>(
               std::underlying_type<fruAreas>::type(x) + 1);
}

inline const std::string& getFruAreaName(fruAreas area)
{
    return fruAreaNames[static_cast<unsigned int>(area)];
}

char sixBitToChar(uint8_t val);

/* 0xd - 0xf are reserved values, but not fatal; use a placeholder char. */
constexpr std::array<char, 6> bcdHighChars = {
    ' ', '-', '.', 'X', 'X', 'X',
};

char bcdPlusToChar(uint8_t val);

bool verifyOffset(std::span<const uint8_t> fruBytes, fruAreas currentArea,
                  uint8_t len);

std::pair<DecodeState, std::string> decodeFRUData(
    std::span<const uint8_t>::const_iterator& iter,
    std::span<const uint8_t>::const_iterator& end, bool isLangEng);

bool checkLangEng(uint8_t lang);

resCodes formatIPMIFRU(
    std::span<const uint8_t> fruBytes,
    std::flat_map<std::string, std::string, std::less<>>& result);

std::string sanitizeFruString(const std::string& value);

std::vector<uint8_t>& getFRUInfo(const uint16_t& bus, const uint8_t& address);

uint8_t calculateChecksum(std::span<const uint8_t>::const_iterator iter,
                          std::span<const uint8_t>::const_iterator end);

uint8_t calculateChecksum(std::span<const uint8_t> fruAreaData);

ssize_t getFieldLength(uint8_t fruFieldTypeLenValue);

struct FruSections
{
    off_t IpmiFruOffset = 0;
    std::array<uint8_t, I2C_SMBUS_BLOCK_MAX> ipmiFruBlock{};

    off_t GigabyteXmlOffset = 0;
};

/// \brief Find a FRU header.
/// \param reader the FRUReader to read via
/// \param errorHelp and a helper string for failures
/// \param blockData buffer to return the last read block
/// \param baseOffset the offset to start the search at;
///        set to 0 to perform search;
///        returns the offset at which a header was found
/// \return whether a header was found
std::optional<FruSections> findFRUHeader(
    FRUReader& reader, const std::string& errorHelp, off_t offset);

/// \brief Read and validate FRU contents.
/// \param reader the FRUReader to read via
/// \param errorHelp and a helper string for failures
/// \return the FRU contents from the file and bool indicating if the FRU Header
/// was found
std::pair<std::vector<uint8_t>, bool> readFRUContents(
    FRUReader& reader, const std::string& errorHelp);

/// \brief Validate an IPMI FRU common header
/// \param blockData the bytes comprising the common header
/// \return true if valid
bool validateHeader(const std::array<uint8_t, I2C_SMBUS_BLOCK_MAX>& blockData);

struct EepromByteLocation
{
    uint8_t address; // Device address
    uint16_t offset; // Offset within that device address
};

/// \brief Get the device address and offset a FRU byte is written at
EepromByteLocation getEepromByteLocation(bool is16Bit, uint8_t address,
                                         uint16_t index);

/// \brief Get offset for a common header area
/// \param area - the area
/// \return the field offset
unsigned int getHeaderAreaFieldOffset(fruAreas area);

/// \brief Choose the D-Bus object path for a FRU that is being published.
///
/// If the FRU was published before under a path for the same product name
/// and that path is not in use, the previous path is returned, so a FRU that
/// drops out of a rescan and comes back keeps its name. Otherwise basePath is
/// used if no matching path exists, or basePath + "_N" with N one above the
/// highest suffix among the used and reserved paths.
///
/// \param basePath - "/xyz/openbmc_project/FruDevice/<product name>"
/// \param previousPath - path this bus/address was last published under
/// \param usedPaths - paths currently published by other FRUs
/// \param reservedPaths - paths previously assigned to other FRUs, which may
/// not be published right now
/// \return the object path to publish the FRU under
sdbusplus::object_path resolveFruObjectPath(
    const sdbusplus::object_path& basePath,
    const std::optional<sdbusplus::object_path>& previousPath,
    const std::set<sdbusplus::object_path>& usedPaths,
    const std::set<sdbusplus::object_path>& reservedPaths);

/// \brief It does format fru data and find productName in the formatted
/// fru data and return productName.
/// \param device - vector that contains device list
/// \param formattedFRU - map that contains formatted FRU data
/// \param bus - bus number of the device
/// \param address - address of the device
/// \param unknownBusObjectCount - Unknown Bus object counter variable
/// \return optional string. it returns productName or NULL

std::optional<std::string> getProductName(
    std::vector<uint8_t>& device,
    std::flat_map<std::string, std::string, std::less<>>& formattedFRU,
    uint32_t bus, uint32_t address, size_t& unknownBusObjectCount);

bool getFruData(std::vector<uint8_t>& fruData, uint32_t bus, uint32_t address);

bool isFieldEditable(std::string_view fieldName);

bool updateAreaChecksum(std::vector<uint8_t>& fruArea);

bool disassembleFruData(std::vector<uint8_t>& fruData,
                        std::vector<std::vector<uint8_t>>& areasData);

bool createDummyArea(fruAreas fruArea, std::vector<uint8_t>& areaData);

bool assembleFruData(std::vector<uint8_t>& fruData,
                     const std::vector<std::vector<uint8_t>>& areasData);

bool setField(const fruAreas& fruAreaToUpdate, std::vector<uint8_t>& areaData,
              const std::string& propertyName, const std::string& value);

bool updateAddProperty(const std::string& propertyValue,
                       const std::string& propertyName,
                       std::vector<uint8_t>& fruData);

std::string parseMacFromGzipXmlHeader(FRUReader& reader, off_t offset);

bool parseI2CHexAddress(std::string_view str, size_t& out);
