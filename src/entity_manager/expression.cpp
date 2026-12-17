// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: Copyright 2017 Intel Corporation, 2022 IBM Corp.

#include "expression.hpp"

#include <phosphor-logging/lg2.hpp>

#include <string_view>

namespace expression
{
std::optional<Operation> parseOperation(std::string& op)
{
    if (op == "+")
    {
        return Operation::addition;
    }
    if (op == "-")
    {
        return Operation::subtraction;
    }
    if (op == "*")
    {
        return Operation::multiplication;
    }
    if (op == R"(%)")
    {
        return Operation::modulo;
    }
    if (op == R"(/)")
    {
        return Operation::division;
    }

    return std::nullopt;
}

std::optional<Integer> evaluate(const Integer& a, Operation op,
                                const Integer& b)
{
    if ((op == Operation::division || op == Operation::modulo) && b == 0)
    {
        lg2::error("Math error: Attempted to divide by zero");
        return std::nullopt;
    }
    switch (op)
    {
        case Operation::addition:
            return Integer(a + b);
        case Operation::subtraction:
            return Integer(a - b);
        case Operation::multiplication:
            return Integer(a * b);
        case Operation::division:
            return Integer(a / b);
        case Operation::modulo:
            return Integer(a % b);
        default:
            lg2::error("Unrecognised template expression operation");
            return std::nullopt;
    }
}

static std::optional<Integer> parseOperand(const std::string& operand)
{
    std::string_view digits = operand;
    bool negative = false;
    if (!digits.empty() && (digits.front() == '-' || digits.front() == '+'))
    {
        negative = digits.front() == '-';
        digits.remove_prefix(1);
    }
    if (digits.empty())
    {
        lg2::error("Invalid template expression operand {STR}", "STR", operand);
        return std::nullopt;
    }
    Integer result = 0;
    for (char digit : digits)
    {
        if (digit < '0' || digit > '9')
        {
            lg2::error("Invalid template expression operand {STR}", "STR",
                       operand);
            return std::nullopt;
        }
        result *= 10;
        result += digit - '0';
    }
    return negative ? -result : result;
}

std::optional<Integer> evaluate(Integer substitute,
                                std::vector<std::string>::iterator curr,
                                std::vector<std::string>::iterator& end)
{
    bool isOperator = true;
    std::optional<Operation> next = Operation::addition;

    for (; curr != end; curr++)
    {
        if (isOperator)
        {
            next = expression::parseOperation(*curr);
            if (!next)
            {
                break;
            }
        }
        else
        {
            auto constant = parseOperand(*curr);
            if (!constant)
            {
                return std::nullopt;
            }
            auto result = evaluate(substitute, *next, *constant);
            if (!result)
            {
                return std::nullopt;
            }
            substitute = *result;
        }
        isOperator = !isOperator;
    }

    end = curr;
    return substitute;
}
} // namespace expression
