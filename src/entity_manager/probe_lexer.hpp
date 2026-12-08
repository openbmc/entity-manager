#pragma once

#include <nlohmann/json.hpp>

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace probe
{

// The kinds of tokens a "Probe" statement can be broken into. See
// docs/probe_grammar.md for the grammar and evaluation semantics.
enum class TokenType
{
    boolTrue,   // TRUE
    boolFalse,  // FALSE
    opAnd,      // AND
    opOr,       // OR
    opNot,      // NOT
    matchOne,   // MATCH_ONE
    groupOpen,  // ( that opens a group of operands
    groupClose, // ) that closes a group of operands
    found,      // FOUND('name'); value holds the name
    dbusProbe,  // iface({...}); dbus holds the parsed interface and properties
};

struct DbusProbe
{
    std::string interface;
    std::map<std::string, nlohmann::json> properties;

    bool operator==(const DbusProbe&) const = default;
};

struct Token
{
    TokenType type;
    // For 'found', the probe name; empty for all other token types.
    std::string value;

    std::optional<DbusProbe> dbus = std::nullopt;

    bool operator==(const Token&) const = default;
};

// Tokenize a probe expression. The caller joins a "Probe" array's statements
// with single spaces first, so a single string is always passed here. Returns
// std::nullopt on a syntax error.
std::optional<std::vector<Token>> lexProbe(std::string_view probe);

} // namespace probe
