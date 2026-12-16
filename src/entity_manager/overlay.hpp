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
                 std::string_view parameters, std::string_view constructor);
int deleteDevice(const std::filesystem::path& busPath, uint64_t address,
                 std::string_view destructor);
void unloadAllOverlays();
bool loadOverlays(const SystemConfiguration& systemConfiguration,
                  boost::asio::io_context& io);
