// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2018 Intel Corporation

#include "block_list.hpp"

#include "fru_utils.hpp"

#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <ranges>
#include <string>
#include <string_view>

namespace fs = std::filesystem;

// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::flat_map<size_t, std::optional<std::flat_set<size_t>>> busBlocklist;

struct AddressBlocklistResult
{
    int rc;
    std::set<size_t> list;
};

AddressBlocklistResult loadAddressBlocklist(const nlohmann::json& data)
{
    auto addrIt = data.find("addresses");
    if (addrIt == data.end())
    {
        return {0, std::set<size_t>()};
    }

    const auto* const addr =
        data["addresses"].get_ptr<const nlohmann::json::array_t*>();

    if (addr == nullptr)
    {
        lg2::error("addresses must be an array");
        return {EINVAL, std::set<size_t>()};
    }

    std::set<size_t> addressBlocklist = {};

    for (const auto& address : *addr)
    {
        const auto* addrS = address.get_ptr<const std::string*>();
        if (addrS == nullptr)
        {
            lg2::error("address must be a string\n");
            return {EINVAL, std::set<size_t>()};
        }

        size_t start = 0;
        size_t end = 0;
        if (!parseI2CHexAddressRange(*addrS, start, end))
        {
            return {EINVAL, std::set<size_t>()};
        }

        addressBlocklist.insert_range(std::views::iota(start, end + 1));
    }

    return {0, addressBlocklist};
}

// once the bus blocklist is made non global,
// return it here too.
// Loads a single block-list file, merging its contents into the global
// busBlocklist and returning the global addresses to skip.
std::set<size_t> loadBlocklist(const fs::path& path)
{
    std::ifstream blocklistStream(path);
    if (!blocklistStream.good())
    {
        // File is optional.
        lg2::error("Cannot open blocklist file {PATH}.\n", "PATH", path);
        return {};
    }

    nlohmann::json data =
        nlohmann::json::parse(blocklistStream, nullptr, false);
    if (data.is_discarded())
    {
        lg2::error(
            "Illegal blocklist file {PATH} detected, cannot validate JSON, exiting",
            "PATH", path);
        std::exit(EXIT_FAILURE);
    }

    // It's expected to have at least one field, "buses" that is an array of the
    // buses by integer. Allow for future options to exclude further aspects,
    // such as specific addresses or ranges.
    if (data.type() != nlohmann::json::value_t::object)
    {
        lg2::error("Illegal blocklist {PATH}, expected to read dictionary",
                   "PATH", path);
        std::exit(EXIT_FAILURE);
    }

    // If buses field is missing, that's fine.
    if (data.count("buses") == 1)
    {
        // Parse the buses array after a little validation.
        auto buses = data.at("buses");
        if (buses.type() != nlohmann::json::value_t::array)
        {
            // Buses field present but invalid, therefore this is an error.
            lg2::error("Invalid contents for blocklist buses field in {PATH}",
                       "PATH", path);
            std::exit(EXIT_FAILURE);
        }

        // Catch exception here for type mismatch.
        try
        {
            for (const auto& busIterator : buses)
            {
                // If bus and addresses field are missing, that's fine.
                if (busIterator.contains("bus") &&
                    busIterator.contains("addresses"))
                {
                    auto busData = busIterator.at("bus");
                    auto bus = busData.get<size_t>();

                    auto addressData = busIterator.at("addresses");
                    auto addresses =
                        addressData.get<std::set<std::string_view>>();

                    auto& block = busBlocklist[bus].emplace();
                    for (const auto& address : addresses)
                    {
                        size_t start = 0;
                        size_t end = 0;
                        if (!parseI2CHexAddressRange(address, start, end))
                        {
                            std::exit(EXIT_FAILURE);
                        }

                        block.insert_range(std::views::iota(start, end + 1));
                    }
                }
                else
                {
                    busBlocklist[busIterator.get<size_t>()] = std::nullopt;
                }
            }
        }
        catch (const nlohmann::detail::type_error& e)
        {
            // Type mismatch is a critical error.
            lg2::error("Invalid bus type: {ERR}", "ERR", e.what());
            std::exit(EXIT_FAILURE);
        }
    }

    const auto [rc, addressBlocklist] = loadAddressBlocklist(data);
    if (rc != 0)
    {
        std::exit(EXIT_FAILURE);
    }

    return addressBlocklist;
}

// Load the block-list, preferring the modern "block-list.json" by default.
// The legacy "blacklist.json" is only used as a fallback when the modern
// file is absent, preserving backward compatibility with existing
// deployments and downstream overlays.
std::set<size_t> loadBlocklists(const fs::path& modernPath,
                                const fs::path& legacyPath)
{
    std::error_code ec;
    if (fs::exists(modernPath, ec) && !ec)
    {
        return loadBlocklist(modernPath);
    }
    return loadBlocklist(legacyPath);
}
