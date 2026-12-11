#include "entity_manager/config_validation.hpp"

#include <unistd.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace
{

class ConfigValidationTest : public ::testing::Test
{
  protected:
    std::filesystem::path schemaDir;

    void SetUp() override
    {
        schemaDir = std::filesystem::temp_directory_path() /
                    ("em_validation_" + std::to_string(getpid()));
        std::filesystem::create_directories(schemaDir / "platform");
    }

    void TearDown() override
    {
        std::filesystem::remove_all(schemaDir);
    }

    void write(const std::string& relative, const std::string& content)
    {
        std::ofstream(schemaDir / relative) << content;
    }
};

TEST_F(ConfigValidationTest, RefAcceptsRecordTheDefinitionAllows)
{
    write("record.json", R"({"$defs": {"Zone": {"type": "object",
        "required": ["Name"], "properties": {"Name": {"type": "string"}}}}})");

    const config_validation::Validator validator(schemaDir,
                                                 "record.json#/$defs/Zone");

    EXPECT_TRUE(validator.validate({{"Name", "Zone 1"}}));
}

TEST_F(ConfigValidationTest, RefRejectsRecordTheDefinitionForbids)
{
    // Without the reference the file root, which has only $defs, would accept
    // this record.
    write("record.json", R"({"$defs": {"Zone": {"type": "object",
        "required": ["Name"]}}})");

    const config_validation::Validator validator(schemaDir,
                                                 "record.json#/$defs/Zone");

    std::vector<config_validation::Error> errors;
    EXPECT_FALSE(validator.validate({{"Type", "Pid.Zone"}}, &errors));
    EXPECT_FALSE(errors.empty());
}

TEST_F(ConfigValidationTest, RefResolvesInSubDirectory)
{
    write("platform/record.json",
          R"({"$defs": {"Bus": {"$ref": "../legacy.json#/$defs/Bus"}}})");
    write("legacy.json", R"({"$defs": {"Bus": {"type": "integer"}}})");

    const config_validation::Validator validator(
        schemaDir, "platform/record.json#/$defs/Bus");

    EXPECT_TRUE(validator.validate(24));
    EXPECT_FALSE(validator.validate("24"));
}

TEST_F(ConfigValidationTest, RefThatCannotBeResolvedThrows)
{
    write("record.json", R"({"$defs": {}})");

    EXPECT_THROW(
        config_validation::Validator(schemaDir, "missing.json#/$defs/Zone"),
        std::exception);
}

TEST_F(ConfigValidationTest, InvalidPatternThrowsWhileValidating)
{
    // The pattern is compiled by the regex engine on the first document, not
    // when the schema is read.
    write("global.json", R"({"type": "string", "pattern": "("})");

    const config_validation::Validator validator(schemaDir / "global.json");

    EXPECT_THROW(validator.validate("Zone 1"), std::exception);
}

} // namespace
