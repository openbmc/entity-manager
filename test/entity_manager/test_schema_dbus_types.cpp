#include "entity_manager/schema_dbus_types.hpp"
#include "entity_manager/utils.hpp"

#include <nlohmann/json.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

using schema_dbus_types::DBusValue;
using schema_dbus_types::recordInterface;
using schema_dbus_types::SchemaDBusTypes;
using schema_dbus_types::Schemas;
using schema_dbus_types::toDBusValue;

TEST(ToDBusValue, ParsesNumericStringsLikeTemplateSubstitution)
{
    EXPECT_EQ(toDBusValue("uint64", "0x1d"), DBusValue{uint64_t{0x1d}});
    EXPECT_EQ(toDBusValue("uint64", "15"), DBusValue{uint64_t{15}});
    EXPECT_EQ(toDBusValue("uint64", "18446744073709551615"),
              DBusValue{std::numeric_limits<uint64_t>::max()});
    EXPECT_EQ(toDBusValue("uint64", 15), DBusValue{uint64_t{15}});
}

TEST(ToDBusValue, RejectsStringThatIsNotANumber)
{
    // A template missing its "$" is still a string once probed.
    EXPECT_EQ(toDBusValue("uint64", "address"), std::nullopt);
    // Zeroed out FRU fields are not taken as numbers.
    EXPECT_EQ(toDBusValue("uint64", "0012"), std::nullopt);
}

TEST(ToDBusValue, RejectsOutOfRangeIntegers)
{
    EXPECT_EQ(toDBusValue("byte", 255), DBusValue{uint8_t{255}});
    EXPECT_EQ(toDBusValue("byte", 256), std::nullopt);
    EXPECT_EQ(toDBusValue("uint64", -1), std::nullopt);
    EXPECT_EQ(toDBusValue("int64", -1), DBusValue{int64_t{-1}});
}

TEST(ToDBusValue, ConvertsWidenedUnsignedTemplateResults)
{
    const uint64_t max = std::numeric_limits<uint64_t>::max();
    const DBusInterface data = {{"MAX", max}, {"ONE", uint64_t{1}}};

    nlohmann::json u64 = "$MAX + 0";
    em_utils::templateCharReplace(u64, data, 0);
    EXPECT_EQ(toDBusValue("uint64", u64), DBusValue{max});
    EXPECT_EQ(toDBusValue("int64", u64), std::nullopt);

    nlohmann::json negativeIntermediate = "$ONE - 5 + 6";
    em_utils::templateCharReplace(negativeIntermediate, data, 0);
    EXPECT_EQ(toDBusValue("uint64", negativeIntermediate),
              DBusValue{uint64_t{2}});

    nlohmann::json wideOperand = "$ONE + 18446744073709551616 - 2";
    em_utils::templateCharReplace(wideOperand, data, 0);
    EXPECT_EQ(toDBusValue("uint64", wideOperand), DBusValue{max});

    nlohmann::json tooLarge = "$MAX + 1";
    em_utils::templateCharReplace(tooLarge, data, 0);
    EXPECT_EQ(toDBusValue("uint64", tooLarge), std::nullopt);

    nlohmann::json tooLargeForByte = "$ONE + 255";
    em_utils::templateCharReplace(tooLargeForByte, data, 0);
    EXPECT_EQ(toDBusValue("byte", tooLargeForByte), std::nullopt);
}

TEST(ToDBusValue, ConvertsNegativeTemplateResults)
{
    const DBusInterface data = {{"ONE", uint64_t{1}},
                                {"MIN", std::numeric_limits<int64_t>::min()}};

    nlohmann::json negative = "$ONE - 5";
    em_utils::templateCharReplace(negative, data, 0);
    EXPECT_EQ(toDBusValue("int64", negative), DBusValue{int64_t{-4}});
    EXPECT_EQ(toDBusValue("uint64", negative), std::nullopt);

    nlohmann::json signedMinimum = "$MIN + 0";
    em_utils::templateCharReplace(signedMinimum, data, 0);
    EXPECT_EQ(toDBusValue("int64", signedMinimum),
              DBusValue{std::numeric_limits<int64_t>::min()});
    EXPECT_EQ(toDBusValue("int64", "-0012"), std::nullopt);
}

TEST(ToDBusValue, RejectsFractionForInteger)
{
    EXPECT_EQ(toDBusValue("uint64", 1.5), std::nullopt);
    EXPECT_EQ(toDBusValue("double", 1.5), DBusValue{1.5});
    EXPECT_EQ(toDBusValue("double", 2), DBusValue{2.0});
}

TEST(ToDBusValue, AcceptsWholeNumberWrittenAsDouble)
{
    // A settable number is written back to the configuration as a double.
    EXPECT_EQ(toDBusValue("uint64", 3.0), DBusValue{uint64_t{3}});
    EXPECT_EQ(toDBusValue("int64", -2.0), DBusValue{int64_t{-2}});
    EXPECT_EQ(toDBusValue("byte", 255.0), DBusValue{uint8_t{255}});
    EXPECT_EQ(toDBusValue("byte", 256.0), std::nullopt);
    EXPECT_EQ(toDBusValue("uint64", -1.0), std::nullopt);
}

TEST(ToDBusValue, KeepsStringsAndBooleansStrict)
{
    EXPECT_EQ(toDBusValue("string", "name"), DBusValue{std::string("name")});
    EXPECT_EQ(toDBusValue("string", 5), std::nullopt);
    EXPECT_EQ(toDBusValue("boolean", true), DBusValue{true});
    EXPECT_EQ(toDBusValue("boolean", "true"), std::nullopt);
}

TEST(ToDBusValue, ConvertsArraysElementByElement)
{
    const nlohmann::json pid = {7, 43, 0, 0, 0, 1};
    const DBusValue bytes = std::vector<uint8_t>{7, 43, 0, 0, 0, 1};
    const DBusValue integers = std::vector<uint64_t>{7, 43, 0, 0, 0, 1};
    EXPECT_EQ(toDBusValue("array[byte]", pid), bytes);
    EXPECT_EQ(toDBusValue("array[uint64]", pid), integers);

    const nlohmann::json badElement = {7, "pid", 0};
    EXPECT_EQ(toDBusValue("array[byte]", badElement), std::nullopt);
    EXPECT_EQ(toDBusValue("array[byte]", 7), std::nullopt);

    const nlohmann::json flags = {true, false};
    const DBusValue booleans = std::vector<bool>{true, false};
    EXPECT_EQ(toDBusValue("array[boolean]", flags), booleans);
    const nlohmann::json badFlag = {true, 1};
    EXPECT_EQ(toDBusValue("array[boolean]", badFlag), std::nullopt);
}

TEST(ToDBusValue, RejectsUnknownTypes)
{
    EXPECT_EQ(toDBusValue("uint32", 7), std::nullopt);
    EXPECT_EQ(toDBusValue("array[uint32]", nlohmann::json::array()),
              std::nullopt);
}

namespace
{

const Schemas noSchemas;

} // namespace

TEST(SchemaDBusTypes, FindsTypesForEveryRecordTypeOfADefinition)
{
    const nlohmann::json schema = nlohmann::json::parse(R"({
        "$defs": {
            "Target": {
                "properties": {
                    "Address": {"type": "string", "x-dbus-type": "uint64"},
                    "Name": {"type": "string"},
                    "Type": {"enum": ["TargetA", "TargetB"]}
                }
            },
            "Other": {
                "properties": {
                    "Address": {"type": "string"},
                    "Type": {"const": "Other"}
                }
            }
        }
    })");

    SchemaDBusTypes types;
    types.addSchema(schema, "target.json", noSchemas);

    EXPECT_EQ(types.find(recordInterface("TargetA"), "Address"), "uint64");
    EXPECT_EQ(types.find(recordInterface("TargetB"), "Address"), "uint64");
    EXPECT_EQ(types.find(recordInterface("TargetA"), "Name"), std::nullopt);
    EXPECT_EQ(types.find(recordInterface("Other"), "Address"), std::nullopt);
    EXPECT_EQ(types.find(recordInterface("Unknown"), "Address"), std::nullopt);
}

TEST(SchemaDBusTypes, IgnoresUnknownDBusTypes)
{
    const nlohmann::json schema = nlohmann::json::parse(R"({
        "$defs": {
            "Target": {
                "properties": {
                    "Address": {"type": "string", "x-dbus-type": "uint32"},
                    "Bus": {"type": "number", "x-dbus-type": "uint64"},
                    "Flags": {"type": "array", "x-dbus-type": "array[uint32]"},
                    "Type": {"const": "Target"}
                }
            }
        }
    })");

    SchemaDBusTypes types;
    types.addSchema(schema, "target.json", noSchemas);

    EXPECT_EQ(types.find(recordInterface("Target"), "Address"), std::nullopt);
    EXPECT_EQ(types.find(recordInterface("Target"), "Flags"), std::nullopt);
    EXPECT_EQ(types.find(recordInterface("Target"), "Bus"), "uint64");
}

TEST(SchemaDBusTypes, FollowsReferencesToOtherSchemas)
{
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "test_schema_dbus_types";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "platform");

    std::ofstream(dir / "common.json") << R"({
        "$defs": {"Pid": {"type": "array", "x-dbus-type": "array[byte]"}}
    })";
    std::ofstream(dir / "mctp.json") << R"({
        "$defs": {"Eid": {"type": "number", "x-dbus-type": "uint64"}}
    })";
    std::ofstream(dir / "platform" / "mctp.json") << R"({
        "$defs": {"Eid": {"type": "number", "x-dbus-type": "byte"}}
    })";
    std::ofstream(dir / "platform" / "target.json") << R"({
        "$defs": {
            "Target": {
                "properties": {
                    "Address": {"$ref": "common.json#/$defs/Pid"},
                    "Bus": {"$ref": "#/$defs/Bus"},
                    "Eid": {"$ref": "mctp.json#/$defs/Eid"},
                    "Type": {"const": "Target"}
                }
            },
            "Bus": {"type": "number", "x-dbus-type": "uint64"}
        }
    })";
    // Comments are allowed in schemas, and a broken one is skipped.
    std::ofstream(dir / "broken.json") << "{ // not closed";

    const SchemaDBusTypes types(dir);

    EXPECT_EQ(types.find(recordInterface("Target"), "Address"), "array[byte]");
    EXPECT_EQ(types.find(recordInterface("Target"), "Bus"), "uint64");
    // The schema next to the referring one wins over one of the same name in
    // the schema directory.
    EXPECT_EQ(types.find(recordInterface("Target"), "Eid"), "byte");

    std::filesystem::remove_all(dir);
}

TEST(SchemaDBusTypes, FollowsChainsOfReferences)
{
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "test_schema_dbus_types_chain";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    // "#" in a definition reached from another schema refers to the schema
    // holding that definition, not to the one the chain started from.
    std::ofstream(dir / "common.json") << R"({
        "$defs": {
            "Pid": {"$ref": "#/$defs/Bytes"},
            "Bytes": {"type": "array", "x-dbus-type": "array[byte]"}
        }
    })";
    std::ofstream(dir / "target.json") << R"({
        "$defs": {
            "Target": {
                "properties": {
                    "Address": {"$ref": "common.json#/$defs/Pid"},
                    "Bus": {"$ref": "#/$defs/Ref1"},
                    "Loop": {"$ref": "#/$defs/Loop"},
                    "Type": {"const": "Target"}
                }
            },
            "Ref1": {"$ref": "#/$defs/Ref2"},
            "Ref2": {"type": "number", "x-dbus-type": "uint64"},
            "Loop": {"$ref": "#/$defs/Loop"}
        }
    })";

    const SchemaDBusTypes types(dir);

    EXPECT_EQ(types.find(recordInterface("Target"), "Address"), "array[byte]");
    EXPECT_EQ(types.find(recordInterface("Target"), "Bus"), "uint64");
    // A reference back to itself is given up on rather than followed forever.
    EXPECT_EQ(types.find(recordInterface("Target"), "Loop"), std::nullopt);

    std::filesystem::remove_all(dir);
}

TEST(SchemaDBusTypes, MissingDirectoryNamesNoTypes)
{
    const SchemaDBusTypes types("/nonexistent/schemas");

    EXPECT_EQ(types.find(recordInterface("Target"), "Address"), std::nullopt);
}

TEST(SchemaDBusTypes, FindsTypesForBoardInterfaces)
{
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() / "test_schema_dbus_types_board";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    // As in global.json and openbmc-dbus.json, a board property named after
    // an interface refers to a definition nested below $defs.
    std::ofstream(dir / "dbus.json") << R"({
        "$defs": {
            "xyz": {
                "Drive": {
                    "properties": {
                        "Capacity": {"type": "number", "x-dbus-type": "uint64"},
                        "Life": {"$ref": "#/$defs/Percent"},
                        "Type": {"enum": ["HDD", "SSD"]}
                    }
                }
            },
            "Percent": {"type": "number", "x-dbus-type": "byte"}
        }
    })";
    std::ofstream(dir / "global.json") << R"({
        "$defs": {
            "Board": {
                "properties": {
                    "xyz.openbmc_project.Inventory.Item.Drive": {
                        "$ref": "dbus.json#/$defs/xyz/Drive"
                    },
                    "xyz.openbmc_project.Inventory.Item.Inline": {
                        "properties": {
                            "Count": {"type": "number", "x-dbus-type": "int64"}
                        }
                    },
                    "Type": {"enum": ["Board"]}
                }
            }
        }
    })";

    const SchemaDBusTypes types(dir);

    const std::string drive = "xyz.openbmc_project.Inventory.Item.Drive";
    EXPECT_EQ(types.find(drive, "Capacity"), "uint64");
    EXPECT_EQ(types.find(drive, "Life"), "byte");
    EXPECT_EQ(types.find(drive, "Type"), std::nullopt);
    EXPECT_EQ(types.find("xyz.openbmc_project.Inventory.Item.Inline", "Count"),
              "int64");
    // The Type of a board property is a property like any other, not the
    // Type of a record.
    EXPECT_EQ(types.find(recordInterface("SSD"), "Life"), std::nullopt);
    EXPECT_EQ(types.find(recordInterface("Board"), "Capacity"), std::nullopt);

    std::filesystem::remove_all(dir);
}

TEST(SchemaDBusTypes, KeepsRecordAndInterfaceTypesApart)
{
    const nlohmann::json schema = nlohmann::json::parse(R"({
        "$defs": {
            "Target": {
                "properties": {
                    "Address": {"type": "string", "x-dbus-type": "uint64"},
                    "Type": {"const": "Target"}
                }
            }
        }
    })");

    SchemaDBusTypes types;
    types.addSchema(schema, "target.json", noSchemas);

    EXPECT_EQ(types.find(recordInterface("Target"), "Address"), "uint64");
    // A record is looked up by the interface it is published on, so the
    // bare Type names nothing.
    EXPECT_EQ(types.find("Target", "Address"), std::nullopt);
}
