// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation

#pragma once

#include "fru_utils.hpp"

#include <sys/types.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <flat_map>
#include <memory>
#include <set>
#include <string>

std::string getEepromPath(size_t bus, size_t address);
bool hasEepromFile(size_t bus, size_t address);
int64_t readFromEeprom(int fd, off_t offset, size_t len, uint8_t* buf);
int getRootBus(size_t bus);
bool isMuxBus(size_t bus);
bool i2cBusExists(uint16_t busNum);
bool findI2CBusPaths(std::flat_map<size_t, std::filesystem::path>& busPaths);
std::set<size_t> findI2CEeproms(int i2cBus,
                                const std::shared_ptr<DeviceMap>& devices);
