#include "entity_manager/configuration.hpp"
#include "entity_manager/utils.hpp"
#include "utils.hpp"

#include <nlohmann/json.hpp>

#include <limits>
#include <string>
#include <variant>

#include "gtest/gtest.h"

using namespace std::string_literals;

TEST(DeriveNewConfiguration, ErasesSharedKeysAndPreservesNewBoards)
{
    SystemConfiguration oldConfiguration;
    oldConfiguration["a"].name = "old a";
    oldConfiguration["b"].name = "old b";
    oldConfiguration["d"].name = "old d";
    SystemConfiguration newConfiguration = oldConfiguration;
    newConfiguration["c"].name = "new c";
    newConfiguration["e"].name = "new e";

    deriveNewConfiguration(oldConfiguration, newConfiguration);

    ASSERT_EQ(newConfiguration.size(), 2);
    EXPECT_EQ(newConfiguration.at("c").name, "new c");
    EXPECT_EQ(newConfiguration.at("e").name, "new e");
    EXPECT_EQ(oldConfiguration.size(), 3);

    newConfiguration = oldConfiguration;
    deriveNewConfiguration(oldConfiguration, newConfiguration);
    EXPECT_TRUE(newConfiguration.empty());
}

TEST(TemplateCharReplace, replaceIndex)
{
    nlohmann::json j = {{"foo", "$index"}};
    DBusInterface data;
    data["BUS"] = 23;

    em_utils::templateCharReplace(j, data, 3);

    EXPECT_EQ(3, j["foo"]);
}

TEST(TemplateCharReplace, ResolvesTypedIntegerMaxima)
{
    nlohmann::json value = {
        {"int8", "$maxint(int8)"},
        {"byte", "$maxint(byte)"},
        {"uint8", "$maxint(uint8)"},
        {"int16", "$maxint(int16)"},
        {"uint16", "$maxint(uint16)"},
        {"int32", "$maxint(int32)"},
        {"uint32", "$maxint(uint32)"},
        {"int64", "$maxint(int64)"},
        {"uint64", "$maxint(uint64)"},
        {"array", {"$maxint(byte)", "$maxint(uint64)"}},
    };
    em_utils::templateCharReplace(value, DBusObject{}, 0);
    EXPECT_EQ(value["int8"], std::numeric_limits<int8_t>::max());
    EXPECT_EQ(value["byte"], std::numeric_limits<uint8_t>::max());
    EXPECT_EQ(value["uint8"], std::numeric_limits<uint8_t>::max());
    EXPECT_EQ(value["int16"], std::numeric_limits<int16_t>::max());
    EXPECT_EQ(value["uint16"], std::numeric_limits<uint16_t>::max());
    EXPECT_EQ(value["int32"], std::numeric_limits<int32_t>::max());
    EXPECT_EQ(value["uint32"], std::numeric_limits<uint32_t>::max());
    EXPECT_EQ(value["int64"], std::numeric_limits<int64_t>::max());
    EXPECT_EQ(value["uint64"], std::numeric_limits<uint64_t>::max());
    EXPECT_EQ(value["array"][0], std::numeric_limits<uint8_t>::max());
    EXPECT_EQ(value["array"][1], std::numeric_limits<uint64_t>::max());
}

TEST(TemplateCharReplace, replaceOneInt)
{
    nlohmann::json j = {{"foo", "$bus"}};
    DBusInterface data;
    data["BUS"] = 23;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = 23;
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, replaceOneStr)
{
    nlohmann::json j = {{"foo", "$TEST"}};
    DBusInterface data;
    data["TEST"] = std::string("Test");

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "Test";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, replaceSecondStr)
{
    nlohmann::json j = {{"foo", "the $TEST"}};
    DBusInterface data;
    data["TEST"] = std::string("Test");

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "the Test";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, replaceMiddleStr)
{
    nlohmann::json j = {{"foo", "the $TEST worked"}};
    DBusInterface data;
    data["TEST"] = std::string("Test");

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "the Test worked";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, replaceLastStr)
{
    nlohmann::json j = {{"foo", "the Test $TEST"}};
    DBusInterface data;
    data["TEST"] = 23;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "the Test 23";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, replaceBeforeLastChar)
{
    nlohmann::json j = {{"foo", "$TEST "}};
    DBusInterface data;
    data["TEST"] = 23;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "23 ";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, replaceNumericStrAsStr)
{
    nlohmann::json j = {{"foo", "$BOARD_SERIAL_NUMBER"}};
    DBusInterface data;
    data["BOARD_SERIAL_NUMBER"] = std::string("1234567890");

    em_utils::templateCharReplace(j, data, 0);

    EXPECT_TRUE(j["foo"].is_string());
    EXPECT_EQ("1234567890", j["foo"]);
}

TEST(TemplateCharReplace, increment)
{
    nlohmann::json j = {{"foo", "3 plus 1 equals $TEST + 1"}};
    DBusInterface data;
    data["TEST"] = 3;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "3 plus 1 equals 4";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, incrementIndex)
{
    nlohmann::json j = {{"foo", "$index + 3"}};
    DBusInterface data;

    em_utils::templateCharReplace(j, data, 2);

    nlohmann::json expected = 5;
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, preservesFailedExpression)
{
    std::string value = "$index + 2 / 0";
    DBusInterface data;

    EXPECT_FALSE(
        em_utils::templateCharReplaceStr(value, data, 3, std::nullopt));
    EXPECT_EQ(value, "$index + 2 / 0");
}

TEST(TemplateCharReplace, EvaluatesWideIntermediate)
{
    std::string value =
        "$TEST * 18446744073709551615 * 2 / 18446744073709551615";
    DBusInterface data = {{"TEST", std::numeric_limits<uint64_t>::max()}};

    EXPECT_FALSE(
        em_utils::templateCharReplaceStr(value, data, 1, std::nullopt));
    EXPECT_EQ(value, "36893488147419103230");
}

TEST(TemplateCharReplace, WidensUntypedArithmetic)
{
    DBusInterface data = {{"MAX", std::numeric_limits<uint64_t>::max()},
                          {"ONE", uint64_t{1}}};
    nlohmann::json value = {{"name", "value $MAX + 1"},
                            {"number", "$ONE - 5 + 6"},
                            {"negative", "$ONE - 5"}};
    em_utils::templateCharReplace(value, data, 0);
    EXPECT_EQ(value["name"], "value 18446744073709551616");
    EXPECT_EQ(value["number"], 2);
    EXPECT_EQ(value["negative"], "-4");
}

TEST(TemplateCharReplace, RejectsInvalidArithmeticInput)
{
    DBusInterface data = {{"VALUE", std::numeric_limits<double>::infinity()}};
    std::string value = "$VALUE + 1";
    EXPECT_FALSE(
        em_utils::templateCharReplaceStr(value, data, 0, std::nullopt));
    EXPECT_EQ(value, "$VALUE + 1");
}

TEST(TemplateCharReplace, preservesFailedExpressionMalformedOperand)
{
    std::string value = "$index + 2junk";
    DBusInterface data;

    EXPECT_FALSE(
        em_utils::templateCharReplaceStr(value, data, 3, std::nullopt));
    EXPECT_EQ(value, "$index + 2junk");
}

TEST(TemplateCharReplace, EvaluatesWideOperand)
{
    std::string value = "$index + 999999999999999999999999999999999999999999";
    DBusInterface data;

    EXPECT_FALSE(
        em_utils::templateCharReplaceStr(value, data, 3, std::nullopt));
    EXPECT_EQ(value, "1000000000000000000000000000000000000000002");
}

TEST(TemplateCharReplace, decrement)
{
    nlohmann::json j = {{"foo", "3 minus 1 equals $TEST - 1 !"}};
    DBusInterface data;
    data["TEST"] = 3;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "3 minus 1 equals 2 !";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, modulus)
{
    nlohmann::json j = {{"foo", "3 mod 2 equals $TEST % 2"}};
    DBusInterface data;
    data["TEST"] = 3;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "3 mod 2 equals 1";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, multiply)
{
    nlohmann::json j = {{"foo", "3 * 2 equals $TEST * 2"}};
    DBusInterface data;
    data["TEST"] = 3;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "3 * 2 equals 6";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, divide)
{
    nlohmann::json j = {{"foo", "4 / 2 equals $TEST / 2"}};
    DBusInterface data;
    data["TEST"] = 4;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "4 / 2 equals 2";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, multiMath)
{
    nlohmann::json j = {{"foo", "4 * 2 % 6 equals $TEST * 2 % 6"}};
    DBusInterface data;
    data["TEST"] = 4;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "4 * 2 % 6 equals 2";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, twoReplacements)
{
    nlohmann::json j = {{"foo", "$FOO $BAR"}};
    DBusInterface data;
    data["FOO"] = std::string("foo");
    data["BAR"] = std::string("bar");

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "foo bar";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, twoReplacementsWithMath)
{
    nlohmann::json j = {{"foo", "4 / 2 equals $TEST / 2 $BAR"}};
    DBusInterface data;
    data["TEST"] = 4;
    data["BAR"] = std::string("bar");

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "4 / 2 equals 2 bar";
}

TEST(TemplateCharReplace, twoReplacementsWithMath2)
{
    nlohmann::json j = {{"foo", "4 / 2 equals $ADDRESS / 2 $BAR"}};
    DBusInterface data;
    data["ADDRESS"] = 4;
    data["BAR"] = std::string("bar");

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "4 / 2 equals 2 bar";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, hexWithLeadingZeros)
{
    nlohmann::json j = {{"foo", "0x0023"}};
    DBusInterface data;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = 0x0023;
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, hexAndWrongCase)
{
    nlohmann::json j = {{"Address", "0x54"},
                        {"Bus", 15},
                        {"Name", "$bus sensor 0"},
                        {"Type", "SomeType"}};

    DBusInterface data;
    data["BUS"] = 15;

    for (auto it = j.begin(); it != j.end(); it++)
    {
        em_utils::templateCharReplace(j, data, 0);
    }
    nlohmann::json expected = {{"Address", 84},
                               {"Bus", 15},
                               {"Name", "15 sensor 0"},
                               {"Type", "SomeType"}};
    EXPECT_EQ(expected, j);
}

TEST(TemplateCharReplace, replaceSecondAsInt)
{
    nlohmann::json j = {{"foo", "twelve is $TEST"}};
    DBusInterface data;
    data["test"] = 12;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "twelve is 12";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, singleHex)
{
    nlohmann::json j = {{"foo", "0x54"}};
    DBusInterface data;

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = 84;
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplace, zeroedOutFRUFieldsAreNotNumbers)
{
    nlohmann::json j = {{"PartNumber", "$BOARD_PART_NUMBER"}};
    DBusInterface data;

    // this represents a zeroed out field in a FRU eeprom
    data["BOARD_PART_NUMBER"] = "00000000000";

    em_utils::templateCharReplace(j, data, 0);

    nlohmann::json expected = "00000000000";
    EXPECT_EQ(expected, j["PartNumber"]);
}

TEST(TemplateCharReplace, leftOverTemplateVars)
{
    nlohmann::json j = {{"foo", "$EXISTENT_VAR and $NON_EXISTENT_VAR"}};

    DBusInterface data;
    data["EXISTENT_VAR"] = std::string("Replaced");

    DBusObject object;
    object["PATH"] = data;

    em_utils::templateCharReplace(j, object, 0);

    nlohmann::json expected = "Replaced and ";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(TemplateCharReplaceStr, replace)
{
    std::string value = "$bus";
    DBusObject obj;
    DBusInterface intf;
    intf["bus"] = 3;
    obj["xyz.openbmc_project.FruDevice"] = intf;

    em_utils::templateCharReplaceStr(value, obj, 0, std::nullopt, true);

    EXPECT_EQ(value, "3");
}

TEST(TemplateCharReplaceStr, index)
{
    std::string value = "$index";
    DBusObject obj;
    DBusInterface intf;
    intf["bus"] = 3;
    obj["xyz.openbmc_project.FruDevice"] = intf;

    em_utils::templateCharReplaceStr(value, obj, 2, std::nullopt, true);

    EXPECT_EQ(value, "2");
}

TEST(TemplateCharReplaceStr, replaceAndExpression)
{
    std::string value = "$bus % 10 + $address";
    DBusObject obj;
    DBusInterface intf;
    intf["address"] = 12;
    intf["bus"] = 2;
    obj["xyz.openbmc_project.FruDevice"] = intf;

    em_utils::templateCharReplaceStr(value, obj, 0, std::nullopt, true);

    EXPECT_EQ(value, "14");
}

TEST(TemplateCharReplaceStr, leftoversTrue)
{
    std::string value = "$bus $leftover";
    DBusObject obj;
    DBusInterface intf;
    intf["bus"] = 2;
    obj["xyz.openbmc_project.FruDevice"] = intf;

    em_utils::templateCharReplaceStr(value, obj, 0, std::nullopt, true);

    EXPECT_EQ(value, "2 ");
}

TEST(TemplateCharReplaceStr, leftoversFalse)
{
    std::string value = "$bus $leftover";
    DBusObject obj;
    DBusInterface intf;
    intf["bus"] = 2;
    obj["xyz.openbmc_project.FruDevice"] = intf;

    em_utils::templateCharReplaceStr(value, obj, 0, std::nullopt, false);

    EXPECT_EQ(value, "2 $leftover");
}

TEST(HandleLeftOverTemplateVars, replaceLeftOverTemplateVar)
{
    nlohmann::json j = {{"foo", "the Test $TEST is $TESTED"}};

    em_utils::handleLeftOverTemplateVars(j);

    nlohmann::json expected = "the Test  is ";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(HandleLeftOverTemplateVars, replaceLeftOverTemplateVarObj)
{
    nlohmann::json::object_t j = {{"foo", "the Test $TEST is $TESTED"}};

    em_utils::handleLeftOverTemplateVars(j);

    nlohmann::json expected = "the Test  is ";
    EXPECT_EQ(expected, j["foo"]);
}

TEST(HandleLeftOverTemplateVars, replaceLeftOverTemplateVarArr)
{
    nlohmann::json::array_t j = {{{"foo", "the Test $TEST is $TESTED"}}};

    em_utils::handleLeftOverTemplateVars(j);

    nlohmann::json expected = "the Test  is ";
    EXPECT_EQ(expected, j[0]["foo"]);
}

TEST(HandleLeftOverTemplateVars, replaceLeftOverTemplateVarString)
{
    std::string s = "the Test $TEST is $TESTED";

    em_utils::handleLeftOverTemplateVars(s);

    nlohmann::json expected = "the Test  is ";
    EXPECT_EQ(expected, s);
}

TEST(MatchProbe, stringEqString)
{
    nlohmann::json j = R"("foo")"_json;
    DBusValueVariant v = "foo"s;
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, stringRegexEqString)
{
    nlohmann::json j = R"("foo*")"_json;
    DBusValueVariant v = "foobar"s;
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, stringNeqString)
{
    nlohmann::json j = R"("foobar")"_json;
    DBusValueVariant v = "foo"s;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringRegexError)
{
    nlohmann::json j = R"("foo[")"_json;
    DBusValueVariant v = "foobar"s;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringRegexNotPrefix)
{
    nlohmann::json j = R"("foo(?!bar)...foo")"_json;
    DBusValueVariant v1 = "foobarfoo"s;
    DBusValueVariant v2 = "foofoofoo"s;
    EXPECT_FALSE(matchProbe(j, v1));
    EXPECT_TRUE(matchProbe(j, v2));
}

TEST(MatchProbe, stringZeroNeqFalse)
{
    nlohmann::json j = R"("0")"_json;
    DBusValueVariant v = false;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringOneNeqTrue)
{
    nlohmann::json j = R"("1")"_json;
    DBusValueVariant v = true;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringElevenNeqTrue)
{
    nlohmann::json j = R"("11")"_json;
    DBusValueVariant v = true;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringFalseNeqFalse)
{
    nlohmann::json j = R"("false")"_json;
    DBusValueVariant v = false;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringTrueNeqTrue)
{
    nlohmann::json j = R"("true")"_json;
    DBusValueVariant v = true;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringFalseNeqTrue)
{
    nlohmann::json j = R"("false")"_json;
    DBusValueVariant v = true;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringNeqUint8)
{
    nlohmann::json j = R"("255")"_json;
    DBusValueVariant v = uint8_t(255);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringNeqUint8Overflow)
{
    nlohmann::json j = R"("65535")"_json;
    DBusValueVariant v = uint8_t(255);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringFalseNeqUint8Zero)
{
    nlohmann::json j = R"("false")"_json;
    DBusValueVariant v = uint8_t(0);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringTrueNeqUint8Zero)
{
    nlohmann::json j = R"("true")"_json;
    DBusValueVariant v = uint8_t(1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringNeqUint32)
{
    nlohmann::json j = R"("11")"_json;
    DBusValueVariant v = uint32_t(11);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringNeqInt32)
{
    nlohmann::json j = R"("-11")"_json;
    DBusValueVariant v = int32_t(-11);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringRegexNeqInt32)
{
    nlohmann::json j = R"("1*4")"_json;
    DBusValueVariant v = int32_t(124);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringNeqUint64)
{
    nlohmann::json j = R"("foo")"_json;
    DBusValueVariant v = uint64_t(65535);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringNeqDouble)
{
    nlohmann::json j = R"("123.4")"_json;
    DBusValueVariant v = double(123.4);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringNeqEmpty)
{
    nlohmann::json j = R"("-123.4")"_json;
    DBusValueVariant v;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, stringNeqArray)
{
    nlohmann::json j = R"("-123.4")"_json;
    DBusValueVariant v = std::vector<uint8_t>{1, 2};
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, boolNeqString)
{
    nlohmann::json j = R"(false)"_json;
    DBusValueVariant v = "false"s;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, trueEqTrue)
{
    nlohmann::json j = R"(true)"_json;
    DBusValueVariant v = true;
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, falseEqFalse)
{
    nlohmann::json j = R"(false)"_json;
    DBusValueVariant v = false;
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, trueNeqFalse)
{
    nlohmann::json j = R"(true)"_json;
    DBusValueVariant v = false;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, trueNeqInt32Zero)
{
    nlohmann::json j = R"(true)"_json;
    DBusValueVariant v = int32_t(0);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, trueNeqInt32NegativeOne)
{
    nlohmann::json j = R"(true)"_json;
    DBusValueVariant v = int32_t(-1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, falseNeqUint32One)
{
    nlohmann::json j = R"(false)"_json;
    DBusValueVariant v = uint32_t(1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, falseNeqUint32Zero)
{
    nlohmann::json j = R"(false)"_json;
    DBusValueVariant v = uint32_t(0);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, trueNeqDoubleNegativeOne)
{
    nlohmann::json j = R"(true)"_json;
    DBusValueVariant v = double(-1.1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, trueNeqDoubleOne)
{
    nlohmann::json j = R"(true)"_json;
    DBusValueVariant v = double(1.0);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, falseNeqDoubleOne)
{
    nlohmann::json j = R"(false)"_json;
    DBusValueVariant v = double(1.0);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, falseNeqDoubleZero)
{
    nlohmann::json j = R"(false)"_json;
    DBusValueVariant v = double(0.0);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, falseNeqEmpty)
{
    nlohmann::json j = R"(false)"_json;
    DBusValueVariant v;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, trueNeqEmpty)
{
    nlohmann::json j = R"(true)"_json;
    DBusValueVariant v;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, trueNeqArray)
{
    nlohmann::json j = R"(true)"_json;
    DBusValueVariant v = std::vector<uint8_t>{1, 2};
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, uintNeqString)
{
    nlohmann::json j = R"(11)"_json;
    DBusValueVariant v = "11"s;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, uintNeqTrue)
{
    nlohmann::json j = R"(1)"_json;
    DBusValueVariant v = true;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, uintNeqFalse)
{
    nlohmann::json j = R"(0)"_json;
    DBusValueVariant v = false;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, uintEqUint8)
{
    nlohmann::json j = R"(11)"_json;
    DBusValueVariant v = uint8_t(11);
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, uintNeqUint8)
{
    nlohmann::json j = R"(11)"_json;
    DBusValueVariant v = uint8_t(12);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, uintNeqUint8Overflow)
{
    nlohmann::json j = R"(65535)"_json;
    DBusValueVariant v = uint8_t(255);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, uintEqInt8)
{
    nlohmann::json j = R"(11)"_json;
    DBusValueVariant v = int8_t(11);
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, uintEqDouble)
{
    nlohmann::json j = R"(11)"_json;
    DBusValueVariant v = double(11.0);
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, uintNeqDouble)
{
    nlohmann::json j = R"(11)"_json;
    DBusValueVariant v = double(11.7);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, uintNeqEmpty)
{
    nlohmann::json j = R"(11)"_json;
    DBusValueVariant v;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, uintNeqArray)
{
    nlohmann::json j = R"(11)"_json;
    DBusValueVariant v = std::vector<uint8_t>{11};
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, intNeqString)
{
    nlohmann::json j = R"(-11)"_json;
    DBusValueVariant v = "-11"s;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, intNeqTrue)
{
    nlohmann::json j = R"(-1)"_json;
    DBusValueVariant v = true;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, intNeqUint8)
{
    nlohmann::json j = R"(-11)"_json;
    DBusValueVariant v = uint8_t(11);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, intEqInt8)
{
    nlohmann::json j = R"(-11)"_json;
    DBusValueVariant v = int8_t(-11);
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, intNeqDouble)
{
    nlohmann::json j = R"(-124)"_json;
    DBusValueVariant v = double(-123.0);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, intEqDouble)
{
    nlohmann::json j = R"(-11)"_json;
    DBusValueVariant v = double(-11.0);
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, intNeqDoubleRound)
{
    nlohmann::json j = R"(-11)"_json;
    DBusValueVariant v = double(-11.7);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, intNeqEmpty)
{
    nlohmann::json j = R"(-11)"_json;
    DBusValueVariant v;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, intNeqArray)
{
    nlohmann::json j = R"(-11)"_json;
    DBusValueVariant v = std::vector<uint8_t>{11};
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, doubleNeqString)
{
    nlohmann::json j = R"(0.0)"_json;
    DBusValueVariant v = "0.0"s;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, doubleNeqFalse)
{
    nlohmann::json j = R"(0.0)"_json;
    DBusValueVariant v = false;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, doubleNeqTrue)
{
    nlohmann::json j = R"(1.0)"_json;
    DBusValueVariant v = true;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, doubleEqInt32)
{
    nlohmann::json j = R"(-124.0)"_json;
    DBusValueVariant v = int32_t(-124);
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, doubleNeqInt32)
{
    nlohmann::json j = R"(-124.0)"_json;
    DBusValueVariant v = int32_t(-123);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, doubleRoundNeqInt)
{
    nlohmann::json j = R"(124.7)"_json;
    DBusValueVariant v = int32_t(124);
    EXPECT_FALSE(matchProbe(j, v));
}
TEST(MatchProbe, doubleEqDouble)
{
    nlohmann::json j = R"(-124.2)"_json;
    DBusValueVariant v = double(-124.2);
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, doubleNeqDouble)
{
    nlohmann::json j = R"(-124.3)"_json;
    DBusValueVariant v = double(-124.2);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, doubleNeqEmpty)
{
    nlohmann::json j = R"(-11.0)"_json;
    DBusValueVariant v;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, doubleNeqArray)
{
    nlohmann::json j = R"(-11.2)"_json;
    DBusValueVariant v = std::vector<uint8_t>{11};
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, arrayNeqString)
{
    nlohmann::json j = R"([1, 2])"_json;
    DBusValueVariant v = "hello"s;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, arrayNeqFalse)
{
    nlohmann::json j = R"([1, 2])"_json;
    DBusValueVariant v = false;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, arrayNeqTrue)
{
    nlohmann::json j = R"([1, 2])"_json;
    DBusValueVariant v = true;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, arrayNeqUint8)
{
    nlohmann::json j = R"([1, 2])"_json;
    DBusValueVariant v = uint8_t(1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, arrayNeqInt32)
{
    nlohmann::json j = R"([1, 2])"_json;
    DBusValueVariant v = int32_t(-1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, arrayNeqDouble)
{
    nlohmann::json j = R"([1, 2])"_json;
    DBusValueVariant v = double(1.1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, arrayEqArray)
{
    nlohmann::json j = R"([1, 2])"_json;
    DBusValueVariant v = std::vector<uint8_t>{1, 2};
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, arrayNeqArrayDiffSize1)
{
    nlohmann::json j = R"([1, 2, 3])"_json;
    DBusValueVariant v = std::vector<uint8_t>{1, 2};
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, arrayNeqArrayDiffSize2)
{
    nlohmann::json j = R"([1, 2])"_json;
    DBusValueVariant v = std::vector<uint8_t>{1, 2, 3};
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, emptyArrayEqEmptyArray)
{
    nlohmann::json j = R"([])"_json;
    DBusValueVariant v = std::vector<uint8_t>{};
    EXPECT_TRUE(matchProbe(j, v));
}

TEST(MatchProbe, emptyArrayNeqArray)
{
    nlohmann::json j = R"([])"_json;
    DBusValueVariant v = std::vector<uint8_t>{1};
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, arrayNeqEmptyArray)
{
    nlohmann::json j = R"([1])"_json;
    DBusValueVariant v = std::vector<uint8_t>{};
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, objNeqString)
{
    nlohmann::json j = R"({"foo": "bar"})"_json;
    DBusValueVariant v = "hello"s;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, objNeqFalse)
{
    nlohmann::json j = R"({"foo": "bar"})"_json;
    DBusValueVariant v = false;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, objNeqTrue)
{
    nlohmann::json j = R"({"foo": "bar"})"_json;
    DBusValueVariant v = true;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, objNeqUint8)
{
    nlohmann::json j = R"({"foo": "bar"})"_json;
    DBusValueVariant v = uint8_t(1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, objNeqInt32)
{
    nlohmann::json j = R"({"foo": "bar"})"_json;
    DBusValueVariant v = int32_t(-1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, objNeqDouble)
{
    nlohmann::json j = R"({"foo": "bar"})"_json;
    DBusValueVariant v = double(1.1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, objNeqArray)
{
    nlohmann::json j = R"({"foo": "bar"})"_json;
    DBusValueVariant v = std::vector<uint8_t>{1, 2};
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, nullNeqString)
{
    nlohmann::json j = R"(null)"_json;
    DBusValueVariant v = "hello"s;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, nullNeqFalse)
{
    nlohmann::json j = R"(null)"_json;
    DBusValueVariant v = false;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, nullNeqTrue)
{
    nlohmann::json j = R"(null)"_json;
    DBusValueVariant v = true;
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, nullNeqUint8)
{
    nlohmann::json j = R"(null)"_json;
    DBusValueVariant v = uint8_t(1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, nullNeqInt32)
{
    nlohmann::json j = R"(null)"_json;
    DBusValueVariant v = int32_t(-1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, nullNeqDouble)
{
    nlohmann::json j = R"(null)"_json;
    DBusValueVariant v = double(1.1);
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(MatchProbe, nullNeqArray)
{
    nlohmann::json j = R"(null)"_json;
    DBusValueVariant v = std::vector<uint8_t>{};
    EXPECT_FALSE(matchProbe(j, v));
}

TEST(BuildInventorySystemPath, noAdjustment)
{
    std::string boardName = "Tyan S8030";
    auto path = em_utils::buildInventorySystemPath(boardName, "Board");

    const auto expect = sdbusplus::object_path(
        "/xyz/openbmc_project/inventory/system/board/Tyan_S8030");

    EXPECT_EQ(expect, path);
}

TEST(BuildInventorySystemPath, needsSanitize)
{
    std::string name = "MBX 1.60";
    auto path = em_utils::buildInventorySystemPath(name, "Chassis");

    const auto expect = sdbusplus::object_path(
        "/xyz/openbmc_project/inventory/system/chassis/MBX_1_60");

    EXPECT_EQ(expect, path);
}

TEST(BuildInventorySystemPath, needsSanitizeUnderscores)
{
    std::string name = "Mt.Mitchell_Motherboard";
    auto path = em_utils::buildInventorySystemPath(name, "Board");

    const auto expect = sdbusplus::object_path(
        "/xyz/openbmc_project/inventory/system/board/Mt_Mitchell_Motherboard");

    EXPECT_EQ(expect, path);
}

TEST(ResolveConfigType, validType)
{
    auto result = em_utils::resolveConfigType("Board");

    if (result.has_value())
    {
        EXPECT_EQ(result.value(), "Board");
    }
    else
    {
        ADD_FAILURE() << "resolveConfigType unexpectedly returned nullopt";
    }
}

TEST(ResolveConfigType, nonDBusPathSafeTypeIsRejected)
{
    EXPECT_FALSE(em_utils::resolveConfigType("My Type"));
}

TEST(ResolveConfigType, underscoreTypeIsAccepted)
{
    auto result = em_utils::resolveConfigType("My_Type");

    if (result.has_value())
    {
        EXPECT_EQ(result.value(), "My_Type");
    }
    else
    {
        ADD_FAILURE() << "resolveConfigType unexpectedly returned nullopt";
    }
}

TEST(ResolveConfigType, emptyTypeIsRejected)
{
    EXPECT_FALSE(em_utils::resolveConfigType(""));
}
