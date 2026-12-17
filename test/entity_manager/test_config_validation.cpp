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
    std::filesystem::path tmpDir;
    std::filesystem::path schemaDir;

    void SetUp() override
    {
        const auto dir = std::filesystem::temp_directory_path() /
                         ("em_validation_" + std::to_string(getpid()));
        ASSERT_TRUE(std::filesystem::create_directory(dir));
        tmpDir = dir;
        schemaDir = std::filesystem::absolute(tmpDir / "schemas");
        std::filesystem::create_directories(schemaDir / "platform");
    }

    void TearDown() override
    {
        if (!tmpDir.empty())
        {
            std::filesystem::remove_all(tmpDir);
        }
    }

    void write(const std::string& relative, const std::string& content)
    {
        std::ofstream file{schemaDir / relative};
        file << content;
        file.close();
        ASSERT_FALSE(file.fail()) << relative;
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

// Without the reference the file root, which has only $defs, would accept this
// record.
TEST_F(ConfigValidationTest, RefRejectsRecordTheDefinitionForbids)
{
    write("record.json", R"({"$defs": {"Zone": {"type": "object",
        "required": ["Name"]}}})");

    const config_validation::Validator validator(schemaDir,
                                                 "record.json#/$defs/Zone");

    std::vector<config_validation::Error> errors;
    EXPECT_FALSE(validator.validate({{"Type", "Pid.Zone"}}, &errors));
    EXPECT_FALSE(errors.empty());
}

// Use ../legacy.json because a reference can go up a level without
// leaving the schema directory.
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
    EXPECT_THROW(
        config_validation::Validator(schemaDir, "missing.json#/$defs/Zone"),
        std::exception);
}

// Keep the absolute path inside the directory so the check for escaping
// relative paths cannot mask a missing absolute path check.
TEST_F(ConfigValidationTest, AbsoluteAndEscapingReferencesThrow)
{
    const std::string zone = R"({"$defs": {"Zone": {"type": "object"}}})";
    write("inside.json", zone);
    write("../outside.json", zone);
    nlohmann::json absolute;
    absolute["$defs"]["Zone"]["$ref"] =
        (schemaDir / "inside.json").string() + "#/$defs/Zone";
    write("absolute.json", absolute.dump());
    write("parent.json",
          R"({"$defs": {"Zone": {"$ref": "../outside.json#/$defs/Zone"}}})");

    EXPECT_THROW(
        config_validation::Validator(schemaDir, "absolute.json#/$defs/Zone"),
        std::exception);
    EXPECT_THROW(
        config_validation::Validator(schemaDir, "parent.json#/$defs/Zone"),
        std::exception);
}

// valijson compiles a pattern only when it validates a document, so a bad
// pattern gets past the constructor.
TEST_F(ConfigValidationTest, InvalidPatternThrowsWhileValidating)
{
    write("global.json", R"({"type": "string", "pattern": "("})");

    const config_validation::Validator validator(schemaDir / "global.json");

    EXPECT_THROW(validator.validate("Zone 1"), std::exception);
}

} // namespace
