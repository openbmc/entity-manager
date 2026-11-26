// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stddef.h>

#include <filesystem>
#include <flat_map>
#include <flat_set>
#include <optional>
#include <set>

using BusBlocklist =
    std::flat_map<size_t, std::optional<std::flat_set<size_t>>>;

struct Blocklist
{
    BusBlocklist buses;
    std::set<size_t> addresses;
};

// An unavailable optional file yields an empty blocklist; invalid contents
// yield std::nullopt.
std::optional<Blocklist> loadBlocklist(const std::filesystem::path& path);

// Load the block-list, preferring the modern "block-list.json" by default.
// The legacy "blacklist.json" is only used as a fallback when the modern
// file is absent, preserving backward compatibility with existing
// deployments and downstream overlays.
std::optional<Blocklist> loadBlocklists(
    const std::filesystem::path& modernPath,
    const std::filesystem::path& legacyPath);
