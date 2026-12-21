// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation

#pragma once

#include "fru_utils.hpp"
#include "nfc.hpp"

#include <boost/asio/io_context.hpp>
#include <sdbusplus/asio/object_server.hpp>

#include <cstddef>
#include <cstdint>
#include <set>
#include <string_view>
#include <vector>

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
extern boost::asio::io_context io;

// Cache of the FRU contents currently published on dbus.
// Key: pair(bus number, address). Value: the FRU bytes last published for it.
using PublishedFruMap =
    std::flat_map<std::pair<size_t, size_t>, std::vector<uint8_t>>;

// Runtime state shared by the fru-device scan/publish paths. All members
// share the same lifetime (owned by main()) and are always passed together.
struct FruDetails
{
    DBusIntfMap dbusInterfaceMap;
    PublishedFruMap publishedFru;
    size_t unknownBusObjectCount = 0;
    bool powerIsOn = false;
    std::set<size_t> addressBlocklist;

    NfcFruState nfcFruState;
};

void addFruObjectToDbus(std::vector<uint8_t>& device, FruDetails& fruDetails,
                        uint32_t bus, uint32_t address,
                        sdbusplus::asio::object_server& objServer);

int busStrToInt(std::string_view busName);
bool writeFRU(uint8_t bus, uint8_t address, const std::vector<uint8_t>& fru);
void rescanOneBus(BusMap& busmap, uint16_t busNum, FruDetails& fruDetails,
                  bool dbusCall, sdbusplus::asio::object_server& objServer);
void rescanBussesCallback(BusMap& busmap, FruDetails& fruDetails,
                          sdbusplus::asio::object_server& objServer);
void rescanBusses(BusMap& busmap, FruDetails& fruDetails,
                  sdbusplus::asio::object_server& objServer);
