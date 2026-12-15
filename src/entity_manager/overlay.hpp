// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation

#pragma once
#include "system_configuration.hpp"

#include <boost/asio/io_context.hpp>
#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <string_view>

int createDevice(const std::filesystem::path& busPath,
                 std::string_view parameters,
                 const std::filesystem::path& constructor);
int deleteDevice(const std::filesystem::path& busPath, uint64_t address,
                 const std::filesystem::path& destructor);
void unloadAllOverlays();
bool loadOverlays(const SystemConfiguration& systemConfiguration,
                  boost::asio::io_context& io);
