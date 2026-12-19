// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2017 Intel Corporation, 2022 IBM Corp.

#pragma once

#include <boost/multiprecision/cpp_int.hpp>

#include <optional>
#include <string>
#include <vector>

namespace expression
{
using Integer = boost::multiprecision::cpp_int;

enum class Operation
{
    addition,
    division,
    multiplication,
    subtraction,
    modulo,
};

std::optional<Operation> parseOperation(const std::string& op);
std::optional<Integer> evaluate(const Integer& a, Operation op,
                                const Integer& b);
std::optional<Integer> evaluate(Integer substitute,
                                std::vector<std::string>::iterator curr,
                                std::vector<std::string>::iterator& end);
} // namespace expression
