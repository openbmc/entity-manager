// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation

#pragma once

#include "fru_utils.hpp"
#include "nfc.hpp"

#include <sdbusplus/asio/object_server.hpp>
#include <sdbusplus/message/native_types.hpp>

#include <cstdint>
#include <flat_map>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// Cache of the FRU contents currently published on dbus.
// Key: pair(bus number, address). Value: the FRU bytes last published for it.
using PublishedFruMap =
    std::flat_map<std::pair<size_t, size_t>, std::vector<uint8_t>>;

// Object path last assigned to each I2C FRU, per product name.
// Key: tuple(bus number, address, base path of the product name).
// Value: the D-Bus object path.
// Unlike dbusInterfaceMap and publishedFru, entries are kept when the
// interface is removed, so a FRU that drops out of a rescan, or that is read
// once with a different product name, is republished under its old path when
// it comes back instead of getting a new "_N" suffix.
using AssignedFruPathMap =
    std::flat_map<std::tuple<size_t, size_t, sdbusplus::object_path>,
                  sdbusplus::object_path>;

// Runtime state shared by the fru-device scan/publish paths. All members
// share the same lifetime (owned by main()) and are always passed together.
struct FruDetails
{
    DBusIntfMap dbusInterfaceMap;
    PublishedFruMap publishedFru;
    AssignedFruPathMap assignedFruPaths;
    size_t unknownBusObjectCount = 0;
    bool powerIsOn = false;
    std::set<size_t> addressBlocklist;

    NfcFruState nfcFruState;
};

void addFruObjectToDbus(std::vector<uint8_t>& device, FruDetails& fruDetails,
                        uint32_t bus, uint32_t address,
                        sdbusplus::asio::object_server& objServer);
