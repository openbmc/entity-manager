#include "entity_manager/em_config.hpp"

#include <nlohmann/json.hpp>

#include <vector>

#include <gtest/gtest.h>

static nlohmann::json::object_t getSampleConfig()
{
    nlohmann::json::object_t threshold1;
    threshold1["Direction"] = "greater than";
    threshold1["Hystersis"] = 0.8;
    threshold1["Name"] = "upper critical";
    threshold1["Severity"] = "1";
    threshold1["Value"] = "40";

    nlohmann::json::object_t configRecord1;
    configRecord1["Type"] = "TMP75";
    configRecord1["Name"] = "SCM_TEMP_C";
    configRecord1["Bus"] = "9";
    configRecord1["Address"] = "0x4b";
    configRecord1["Thresholds"] = nlohmann::json::array_t();
    configRecord1["Thresholds"].emplace_back(threshold1);

    nlohmann::json::array_t exposesArray;
    exposesArray.emplace_back(configRecord1);

    nlohmann::json::object_t input;
    input["Exposes"] = exposesArray;
    input["Name"] = "Santa Barbara SCM";
    input["Probe"] = nlohmann::json::array_t();
    input["Probe"].emplace_back(
        "xyz.openbmc_project.FruDevice({'BOARD_PRODUCT_NAME': 'Santa Barbara SCM'})");
    input["Type"] = "Board";
    input["xyz.openbmc_project.Inventory.Item.System"] =
        nlohmann::json::object_t();

    return input;
}

TEST(EMConfig, MissingName)
{
    nlohmann::json::object_t input = getSampleConfig();
    ASSERT_EQ(input.erase("Name"), 1);

    std::optional<EMConfig> optConfig = EMConfig::fromJson(input);
    ASSERT_FALSE(optConfig.has_value());
}

TEST(EMConfig, MissingType)
{
    nlohmann::json::object_t input = getSampleConfig();
    ASSERT_EQ(input.erase("Type"), 1);

    std::optional<EMConfig> optConfig = EMConfig::fromJson(input);
    ASSERT_FALSE(optConfig.has_value());
}

TEST(EMConfig, ParseNameAndType)
{
    const nlohmann::json::object_t input = getSampleConfig();

    std::optional<EMConfig> optConfig = EMConfig::fromJson(input);

    if (!optConfig.has_value())
    {
        throw std::invalid_argument("did not parse");
    }

    auto& config = optConfig.value();

    EXPECT_EQ(config.name, "Santa Barbara SCM");
    EXPECT_EQ(config.type, "Board");
}

TEST(EMConfig, ParseProbeSingle)
{
    nlohmann::json::object_t input = getSampleConfig();
    input["Probe"] =
        "xyz.openbmc_project.FruDevice({'BOARD_PRODUCT_NAME': 'Santa Barbara SCM'})";

    std::optional<EMConfig> optConfig = EMConfig::fromJson(input);

    if (!optConfig.has_value())
    {
        throw std::invalid_argument("did not parse");
    }

    auto& config = optConfig.value();

    EXPECT_EQ(config.probeStmt.size(), 1);
    EXPECT_FALSE(config.isArrayProbeStmt);
    EXPECT_EQ(config.toJson().at("Probe"), input.at("Probe"));
    EXPECT_TRUE(
        config.probeStmt[0].starts_with("xyz.openbmc_project.FruDevice"));
}

TEST(EMConfig, ParseProbeArray)
{
    nlohmann::json::object_t input = getSampleConfig();

    input["Probe"] = nlohmann::json::array_t();
    input["Probe"].emplace_back(
        "xyz.openbmc_project.FruDevice({'BOARD_PRODUCT_NAME': '.*SBP1'})");
    input["Probe"].emplace_back("AND");
    input["Probe"].emplace_back(
        "xyz.openbmc_project.Inventory.Item({'PrettyName': 'RSSD03', 'Present': true})");
    input["Probe"].emplace_back("MATCH_ONE");

    std::optional<EMConfig> optConfig = EMConfig::fromJson(input);

    if (!optConfig.has_value())
    {
        throw std::invalid_argument("did not parse");
    }
    auto& config = optConfig.value();

    EXPECT_EQ(config.probeStmt.size(), 4);
    EXPECT_EQ(config.probeStmt[1], "AND");
    EXPECT_EQ(config.probeTokens.size(), 4);
}

TEST(EMConfig, RejectsEmptyProbe)
{
    nlohmann::json::object_t input = getSampleConfig();
    input["Probe"] = nlohmann::json::array_t();

    ASSERT_FALSE(EMConfig::fromJson(input).has_value());
}

TEST(EMConfig, RejectsProbeThatDoesNotParse)
{
    nlohmann::json::object_t input = getSampleConfig();
    input["Probe"] = "xyz.openbmc_project.FruDevice({'A': })";

    ASSERT_FALSE(EMConfig::fromJson(input).has_value());
}

TEST(EMConfig, ParseExposes)
{
    const nlohmann::json::object_t input = getSampleConfig();

    std::optional<EMConfig> optConfig = EMConfig::fromJson(input);

    if (!optConfig.has_value())
    {
        throw std::invalid_argument("did not parse");
    }
    auto& config = optConfig.value();

    EXPECT_EQ(config.exposesRecords.size(), 1);
    EXPECT_EQ(config.exposesRecords[0]["Name"], "SCM_TEMP_C");
    EXPECT_EQ(config.exposesRecords[0]["Type"], "TMP75");
}

TEST(EMConfig, ParseExtraInterfaces)
{
    const nlohmann::json::object_t input = getSampleConfig();

    std::optional<EMConfig> optConfig = EMConfig::fromJson(input);

    if (!optConfig.has_value())
    {
        throw std::invalid_argument("did not parse");
    }
    auto& config = optConfig.value();

    ASSERT_EQ(config.extraObjects.size(), 1U);
    EXPECT_FALSE(config.extraObjects[0].name.has_value());
    EXPECT_TRUE(config.extraObjects[0].interfaces.contains(
        "xyz.openbmc_project.Inventory.Item.System"));
    EXPECT_EQ(config.extraObjects[0]
                  .interfaces["xyz.openbmc_project.Inventory.Item.System"]
                  .size(),
              0);
}

TEST(EMConfig, RoundTrip)
{
    // Test that EMConfig can reproduce the config which was passed into it.
    const nlohmann::json::object_t input = getSampleConfig();

    std::optional<EMConfig> optConfig = EMConfig::fromJson(input);

    if (!optConfig.has_value())
    {
        throw std::invalid_argument("did not parse");
    }
    auto& config = optConfig.value();

    const nlohmann::json out = config.toJson();

    const nlohmann::json::object_t* outObj =
        out.get_ptr<const nlohmann::json::object_t*>();

    ASSERT_TRUE(outObj != nullptr);

    EXPECT_EQ(*outObj, input);
}

TEST(EMConfig, PreservesExposePowerState)
{
    nlohmann::json::object_t input = getSampleConfig();
    input["Exposes"].at(0)["PowerState"] = "BiosPost";

    std::optional<EMConfig> optConfig = EMConfig::fromJson(input);

    if (!optConfig.has_value())
    {
        throw std::invalid_argument("did not parse");
    }

    auto& config = optConfig.value();

    EXPECT_EQ(config.exposesRecords.at(0).at("PowerState"), "BiosPost");
    EXPECT_EQ(config.toJson(), nlohmann::json(input));
}

TEST(EMConfig, SerializesDeletedSlotsAsNull)
{
    EMConfig config;
    config.exposesRecords = {
        {},
        {{"Name", "Disabled"}, {"Type", "TMP75"}, {"Status", "disabled"}},
        {{"Name", "Active"}, {"Type", "TMP75"}}};

    const auto serialized = config.toJson().at("Exposes");

    ASSERT_EQ(serialized.size(), 3U);
    EXPECT_TRUE(serialized.at(0).is_null());
    EXPECT_EQ(serialized.at(1), nlohmann::json(config.exposesRecords.at(1)));
    EXPECT_EQ(serialized.at(2), nlohmann::json(config.exposesRecords.at(2)));
}

TEST(EMConfig, RejectsEmptySourceExpose)
{
    auto input = getSampleConfig();
    input["Exposes"].push_back(nlohmann::json::object());

    EXPECT_FALSE(EMConfig::fromJson(input).has_value());
}

TEST(EMConfig, ParseExtraAndRoundTrip)
{
    nlohmann::json::object_t input = getSampleConfig();
    input["Extra"] = nlohmann::json::array(
        {{{"Name", "NIC0"},
          {"Interfaces",
           {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
             {{"MACAddress", "$CHASSIS_INFO_AM1"}}}}}},
         {{"Name", "NIC1"},
          {"Interfaces",
           {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
             {{"MACAddress", "$CHASSIS_INFO_AM2"}}},
            {"xyz.openbmc_project.Inventory.Decorator.LocationCode",
             {{"LocationCode", "J1"}}}}}}});

    std::optional<EMConfig> optConfig = EMConfig::fromJson(input);

    if (!optConfig.has_value())
    {
        throw std::invalid_argument("did not parse");
    }

    const auto& config = optConfig.value();

    // The sample config's top-level interface is the unnamed entry, followed
    // by the two Extra records.
    ASSERT_EQ(config.extraObjects.size(), 3U);
    EXPECT_FALSE(config.extraObjects[0].name.has_value());
    EXPECT_EQ(*config.extraObjects[1].name, "NIC0");
    ASSERT_TRUE(config.extraObjects[1].interfaces.contains(
        "xyz.openbmc_project.Inventory.Item.NetworkInterface"));
    EXPECT_EQ(config.extraObjects[1]
                  .interfaces
                  .at("xyz.openbmc_project.Inventory.Item.NetworkInterface")
                  .at("MACAddress"),
              "$CHASSIS_INFO_AM1");
    EXPECT_EQ(*config.extraObjects[2].name, "NIC1");
    EXPECT_EQ(config.extraObjects[2].interfaces.size(), 2U);
    EXPECT_EQ(config.toJson(), nlohmann::json(input));
}

TEST(EMConfig, RejectsInvalidExtra)
{
    const std::vector<nlohmann::json> invalidExtras = {
        nlohmann::json::object(),
        nlohmann::json::array({"not-an-object"}),
        nlohmann::json::array({{{"Interfaces",
                                 {{"xyz.openbmc_project.Inventory.Item.Bmc",
                                   nlohmann::json::object()}}}}}),
        nlohmann::json::array({{{"Name", ""},
                                {"Interfaces",
                                 {{"xyz.openbmc_project.Inventory.Item.Bmc",
                                   nlohmann::json::object()}}}}}),
        nlohmann::json::array({{{"Name", "NIC0"}}}),
        nlohmann::json::array(
            {{{"Name", "NIC0"}, {"Interfaces", nlohmann::json::array()}}}),
        nlohmann::json::array(
            {{{"Name", "NIC0"}, {"Interfaces", nlohmann::json::object()}}}),
        nlohmann::json::array(
            {{{"Name", "NIC0"},
              {"Interfaces",
               {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                 "not-an-object"}}}}}),
        nlohmann::json::array(),
        nlohmann::json::array({{{"Name", "NIC0"},
                                {"Interfaces",
                                 {{"xyz.openbmc_project.Inventory.Item.Bmc",
                                   nlohmann::json::object()}}},
                                {"Unexpected", true}}}),
        nlohmann::json::array(
            {{{"Name", "NIC0"},
              {"Interfaces",
               {{"xyz.openbmc_project.Inventory.Item.Bmc",
                 nlohmann::json::object()}}}},
             {{"Name", "NIC0"},
              {"Interfaces",
               {{"xyz.openbmc_project.Inventory.Item.System",
                 nlohmann::json::object()}}}}}),
        nlohmann::json::array(
            {{{"Name", "NIC0"},
              {"Interfaces",
               {{"com.example.Foo", nlohmann::json::object()}}}}}),
        nlohmann::json::array({{{"Name", "NIC0"},
                                {"Interfaces",
                                 {{"xyz.openbmc_project.Inventory-Item",
                                   nlohmann::json::object()}}}}}),
    };

    for (const auto& badExtra : invalidExtras)
    {
        SCOPED_TRACE(badExtra.dump());
        nlohmann::json::object_t input = getSampleConfig();
        input["Extra"] = badExtra;
        EXPECT_FALSE(EMConfig::fromJson(input).has_value());
    }
}
