#pragma once

#include "probe_lexer.hpp"
#include "probe_parser.hpp"

#include <nlohmann/json.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

struct ConfigProbe
{
    static std::optional<ConfigProbe> fromJson(const nlohmann::json& value);
    nlohmann::json toJson() const;

    bool isArrayProbeStmt = true;
    std::vector<std::string> probeStmt;
    // Interfaces to collect are read from the tokens. Copies made during
    // a scan share the immutable syntax tree.
    std::vector<probe::Token> probeTokens;
    std::shared_ptr<const probe::Ast> probeAst;
};
