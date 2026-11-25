// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2017 Intel Corporation

#pragma once

#include <unistd.h>

#include <nlohmann/json.hpp>
#include <sdbusplus/asio/connection.hpp>

#include <charconv>
#include <cstdint>
#include <filesystem>
#include <flat_map>
#include <optional>

using DBusValueVariant =
    std::variant<std::string, int64_t, uint64_t, double, int32_t, uint32_t,
                 int16_t, uint16_t, uint8_t, bool, std::vector<uint8_t>,
                 std::vector<std::string>, sdbusplus::object_path>;
using DBusInterface = std::flat_map<std::string, DBusValueVariant, std::less<>>;
using DBusObject = std::flat_map<std::string, DBusInterface, std::less<>>;
using MapperGetSubTreeResponse =
    std::flat_map<std::string, DBusObject, std::less<>>;
using DBusManagedObjectsType =
    std::map<sdbusplus::object_path,
             std::map<std::string, std::map<std::string, DBusValueVariant>>>;
using FirstIndex = size_t;
using LastIndex = size_t;

class Fd
{
  public:
    explicit Fd(int fd) : fd(fd) {}
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd()
    {
        if (fd >= 0)
        {
            close(fd);
        }
    }
    int get() const
    {
        return fd;
    }

  private:
    int fd;
};

// On success the caller owns the descriptor.
std::optional<int> createInotifyWatch(const char* path, uint32_t mask);

bool findFiles(const std::filesystem::path& dirPath,
               const std::string& matchString,
               std::vector<std::filesystem::path>& foundPaths);
bool findFiles(const std::vector<std::filesystem::path>& dirPaths,
               const std::string& matchString,
               std::vector<std::filesystem::path>& foundPaths);

bool getI2cDevicePaths(const std::filesystem::path& dirPath,
                       std::flat_map<size_t, std::filesystem::path>& busPaths);

/// \brief Match a Dbus property against a probe statement.
/// \param probe the probe statement to match against.
/// \param dbusValue the property value being matched to a probe.
/// \return true if the dbusValue matched the probe otherwise false.
bool matchProbe(const nlohmann::json& probe, const DBusValueVariant& dbusValue);

inline char asciiToLower(char c)
{
    // Converts a character to lower case without relying on std::locale
    if ('A' <= c && c <= 'Z')
    {
        c -= static_cast<char>('A' - 'a');
    }
    return c;
}

template <typename T>
auto iFindFirst(T&& str, std::string_view sub)
{
    return std::ranges::search(str, sub, [](char a, char b) {
        return asciiToLower(a) == asciiToLower(b);
    });
}

std::vector<std::string> split(std::string_view str, char delim);

void iReplaceAll(std::string& str, std::string_view search,
                 std::string_view replace);

void replaceAll(std::string& str, std::string_view search,
                std::string_view replace);

std::string toLowerCopy(std::string_view str);

// @returns -1 on error
int parseMuxDeviceRootBus(std::string_view muxDeviceName);

template <typename T>
std::from_chars_result fromCharsWrapper(const std::string_view& str, T& out,
                                        bool& fullMatch, int base = 10)
{
    auto result = std::from_chars(
        str.data(), std::next(str.begin(), str.size()), out, base);

    fullMatch = result.ptr == std::next(str.begin(), str.size());

    return result;
}
