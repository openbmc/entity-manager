#include "entity_manager/expression.hpp"

#include <array>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

TEST(Expression, EvaluatesValidOperands)
{
    std::vector<std::string> tokens = {"+", "2", "*", "3"};
    auto end = tokens.end();

    EXPECT_EQ(expression::evaluate(1, tokens.begin(), end), 9);
    EXPECT_EQ(end, tokens.end());
}

TEST(Expression, RejectsTrailingCharactersInOperand)
{
    std::vector<std::string> tokens = {"+", "2junk", "*", "3"};
    auto end = tokens.end();

    EXPECT_EQ(expression::evaluate(3, tokens.begin(), end), std::nullopt);
}

TEST(Expression, RejectsNonNumericOperand)
{
    std::vector<std::string> tokens = {"+", "junk"};
    auto end = tokens.end();

    EXPECT_EQ(expression::evaluate(3, tokens.begin(), end), std::nullopt);
}

TEST(Expression, RejectsOutOfRangeOperand)
{
    std::vector<std::string> tokens = {"+", "9999999999999999999999999"};
    auto end = tokens.end();

    EXPECT_EQ(expression::evaluate(3, tokens.begin(), end), std::nullopt);
}

TEST(Expression, RejectsDivisionByZero)
{
    std::vector<std::string> tokens = {"/", "0"};
    auto end = tokens.end();

    EXPECT_EQ(expression::evaluate(3, tokens.begin(), end), std::nullopt);
}

TEST(Expression, RejectsModuloByZero)
{
    EXPECT_EQ(expression::evaluate(3, expression::Operation::modulo, 0),
              std::nullopt);
}

TEST(Expression, EvaluatesArithmeticOperations)
{
    EXPECT_EQ(expression::evaluate(3, expression::Operation::addition, -3), 0);
    EXPECT_EQ(expression::evaluate(3, expression::Operation::subtraction, 5),
              -2);
    EXPECT_EQ(expression::evaluate(3, expression::Operation::multiplication, 2),
              6);
    EXPECT_EQ(expression::evaluate(6, expression::Operation::division, 2), 3);
    EXPECT_EQ(expression::evaluate(7, expression::Operation::modulo, 2), 1);
}

TEST(Expression, ChecksArithmeticBoundaries)
{
    using expression::Operation;
    constexpr int min = std::numeric_limits<int>::min();
    constexpr int max = std::numeric_limits<int>::max();
    struct Case
    {
        int a{};
        Operation op{};
        int b{};
        std::optional<int> expected;
    };
    const std::array cases = {
        Case{max, Operation::addition, 1, std::nullopt},
        Case{min, Operation::addition, -1, std::nullopt},
        Case{max, Operation::addition, 0, max},
        Case{min, Operation::addition, 0, min},
        Case{max - 1, Operation::addition, 1, max},
        Case{min + 1, Operation::addition, -1, min},
        Case{min, Operation::addition, max, -1},
        Case{max, Operation::addition, min, -1},
        Case{min, Operation::subtraction, 1, std::nullopt},
        Case{max, Operation::subtraction, -1, std::nullopt},
        Case{0, Operation::subtraction, min, std::nullopt},
        Case{-1, Operation::subtraction, min, max},
        Case{min, Operation::subtraction, 0, min},
        Case{max, Operation::subtraction, 0, max},
        Case{min + 1, Operation::subtraction, 1, min},
        Case{max - 1, Operation::subtraction, -1, max},
        Case{max, Operation::multiplication, 2, std::nullopt},
        Case{min, Operation::multiplication, 2, std::nullopt},
        Case{min, Operation::multiplication, -1, std::nullopt},
        Case{-1, Operation::multiplication, min, std::nullopt},
        Case{min, Operation::multiplication, min, std::nullopt},
        Case{max, Operation::multiplication, -2, std::nullopt},
        Case{2, Operation::multiplication, min, std::nullopt},
        Case{-2, Operation::multiplication, max, std::nullopt},
        Case{-2, Operation::multiplication, -3, 6},
        Case{2, Operation::multiplication, -3, -6},
        Case{-2, Operation::multiplication, 3, -6},
        Case{max / 2, Operation::multiplication, 2, max - 1},
        Case{max / 2 + 1, Operation::multiplication, 2, std::nullopt},
        Case{min / 2, Operation::multiplication, 2, min},
        Case{min / 2 - 1, Operation::multiplication, 2, std::nullopt},
        Case{max, Operation::multiplication, 1, max},
        Case{min, Operation::multiplication, 1, min},
        Case{min, Operation::multiplication, 0, 0},
        Case{0, Operation::multiplication, min, 0},
        Case{min, Operation::division, -1, std::nullopt},
        Case{min, Operation::modulo, -1, std::nullopt},
        Case{min, Operation::division, 1, min},
        Case{min, Operation::modulo, 1, 0},
    };
    for (const auto& test : cases)
    {
        SCOPED_TRACE(testing::Message()
                     << test.a << " " << static_cast<int>(test.op) << " "
                     << test.b);
        EXPECT_EQ(expression::evaluate(test.a, test.op, test.b), test.expected);
    }
}

TEST(Expression, PropagatesOverflowAfterValidOperation)
{
    std::vector<std::string> tokens = {"+", "1", "*", "2"};
    auto end = tokens.end();

    EXPECT_EQ(expression::evaluate(std::numeric_limits<int>::max() - 1,
                                   tokens.begin(), end),
              std::nullopt);
    EXPECT_EQ(end, tokens.end());
}

TEST(Expression, PropagatesFailureAfterValidOperation)
{
    std::vector<std::string> tokens = {"+", "2", "/", "0"};
    auto end = tokens.end();

    EXPECT_EQ(expression::evaluate(3, tokens.begin(), end), std::nullopt);
    EXPECT_EQ(end, tokens.end());
}

TEST(Expression, StopsBeforeLiteralSuffix)
{
    std::vector<std::string> tokens = {"-", "3", "sensor"};
    auto end = tokens.end();

    EXPECT_EQ(expression::evaluate(3, tokens.begin(), end), 0);
    EXPECT_EQ(end, tokens.begin() + 2);
}
