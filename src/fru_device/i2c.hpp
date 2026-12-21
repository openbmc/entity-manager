// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation

#pragma once

#include <sys/types.h>

#include <cstdint>
#include <filesystem>
#include <optional>

int openI2CBus(const std::filesystem::path& i2cBus, int bus);
void closeI2CBus(int file);
bool i2cProbeDevice(int file, int bus, int addr);
std::optional<bool> isDevice16Bit(int file, uint16_t address);
int64_t readI2CData(bool is16bit, bool isBytewise, int file, uint16_t address,
                    off_t offset, size_t len, uint8_t* buf);
