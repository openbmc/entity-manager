#pragma once

#include <array>
#include <cstdint>
#include <string_view>

// FIPS 180-4 SHA-256 digest used to verify lazy-hydrated config snapshots
// without adding an external crypto dependency.
std::array<uint8_t, 32> sha256(std::string_view input);
