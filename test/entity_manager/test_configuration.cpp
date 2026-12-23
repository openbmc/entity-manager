#include "entity_manager/configuration.hpp"
#include "entity_manager/sha256.hpp"

#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

#include <gtest/gtest.h>

#ifndef SCHEMA_DIR
#define SCHEMA_DIR "."
#endif

class ConfigurationTest : public ::testing::Test
{
  protected:
    std::filesystem::path tmpDir;

    void SetUp() override
    {
        tmpDir = std::filesystem::temp_directory_path() /
                 ("em_configuration_test_" + std::to_string(getpid()));
        std::filesystem::create_directories(tmpDir);
    }

    void TearDown() override
    {
        std::filesystem::remove_all(tmpDir);
    }

    void writeFile(const std::string& name, const nlohmann::json& content)
    {
        std::ofstream file{tmpDir / name};
        file << content.dump();
    }

    void writeRawFile(const std::string& name, const std::string& content)
    {
        std::ofstream file{tmpDir / name};
        file << content;
    }

    static const EMConfigProbe* findByName(const Configuration& config,
                                           const std::string& name)
    {
        for (const auto& entry : config.configurations)
        {
            if (entry.name == name)
            {
                return &entry;
            }
        }
        return nullptr;
    }
};

static nlohmann::json makeRecord(const std::string& name,
                                 const std::vector<std::string>& probe)
{
    return {{"Exposes", nlohmann::json::array()},
            {"Name", name},
            {"Probe", probe},
            {"Type", "Board"}};
}

// A configuration whose probe is empty or does not parse is not added.
TEST_F(ConfigurationTest, DropsConfigurationsWithInvalidProbe)
{
    // The loader adds configurations at two places: for a file holding an
    // array (a.json) and for a file holding a single configuration (b.json).
    // The invalid record in a.json comes first, so dropping it must not stop
    // the valid one after it.
    writeFile(
        "a.json",
        nlohmann::json::array(
            {makeRecord(
                 "Yosemite 4 Sentinel Dome T1 Slot $bus % 15",
                 {"xyz.openbmc_project.FruDevice({'BOARD_PRODUCT_NAME': })"}),
             makeRecord(
                 "Yosemite 4 Management Board",
                 {"xyz.openbmc_project.FruDevice({'BOARD_PRODUCT_NAME': 'Management Board wBMC'})"})}));
    writeFile("b.json",
              makeRecord(
                  "Yosemite 4 Sentinel Dome T2 Slot $bus % 15",
                  {"xyz.openbmc_project.FruDevice({'BOARD_PRODUCT_NAME': })"}));
    // An empty Probe is invalid as well, but nothing else rejects it before the
    // loader.
    writeFile(
        "c.json",
        makeRecord("Yosemite 4 Sentinel Dome T2 with Retimer Slot $bus % 15",
                   {}));

    Configuration config({tmpDir}, std::filesystem::path{SCHEMA_DIR});

    ASSERT_EQ(config.configurations.size(), 1);
    EXPECT_EQ(config.configurations.at(0).name, "Yosemite 4 Management Board");
    EXPECT_EQ(config.probeInterfaces, (std::unordered_set<std::string>{
                                          "xyz.openbmc_project.FruDevice"}));
}

TEST_F(ConfigurationTest, LazyHydrationMatchesFullParseForArrayAndSingleObject)
{
    const nlohmann::json firstDup = {
        {"Exposes", nlohmann::json::array({{{"Address", "0x48"},
                                            {"Bus", 1},
                                            {"Name", "Temp A"},
                                            {"Type", "TMP75"}}})},
        {"Extra",
         nlohmann::json::array(
             {{{"Interfaces",
                {{"xyz.openbmc_project.Inventory.Item.NetworkInterface",
                  {{"MACAddress", "02:00:00:00:00:01"}}}}},
               {"Name", "NIC0"}}})},
        {"Name", "Dup Board"},
        {"Probe", "TRUE"},
        {"Type", "Board"},
        {"xyz.openbmc_project.Inventory.Item.System",
         nlohmann::json::object()}};

    const nlohmann::json secondDup = {
        {"Exposes", nlohmann::json::array({{{"Address", "0x49"},
                                            {"Bus", 2},
                                            {"Name", "Temp B"},
                                            {"Type", "TMP75"}}})},
        {"Name", "Dup Board"},
        {"Probe", nlohmann::json::array({"FOUND('Other Board')"})},
        {"Type", "Board"}};

    // Put an invalid entry at index 0 so valid entries sit at non-zero array
    // indices and duplicate names share the same file.
    writeFile("array.json",
              nlohmann::json::array(
                  {makeRecord("Invalid Entry",
                              {"xyz.openbmc_project.FruDevice({'NAME': })"}),
                   firstDup, secondDup}));

    // Keep JSON comments to verify ignore_comments parity on hydration.
    writeRawFile("single.json", R"({
        // Single-object configuration with comment
        "Exposes": [
            {
                "Name": "Single Temp",
                "Type": "TMP75",
                "Bus": 3,
                "Address": "0x4a"
            }
        ],
        "Name": "Other Board",
        "Probe": "TRUE",
        "Type": "Chassis",
        "xyz.openbmc_project.Inventory.Item.Chassis": {}
    })");

    const nlohmann::json singleExpected = nlohmann::json::parse(std::string(R"({
            "Exposes": [
                {
                    "Name": "Single Temp",
                    "Type": "TMP75",
                    "Bus": 3,
                    "Address": "0x4a"
                }
            ],
            "Name": "Other Board",
            "Probe": "TRUE",
            "Type": "Chassis",
            "xyz.openbmc_project.Inventory.Item.Chassis": {}
        })"));

    Configuration config({tmpDir}, std::filesystem::path{SCHEMA_DIR});
    ASSERT_EQ(config.configurations.size(), 3U);

    const EMConfigProbe* dupOne = nullptr;
    const EMConfigProbe* dupTwo = nullptr;
    const EMConfigProbe* single = nullptr;

    for (const auto& entry : config.configurations)
    {
        EXPECT_FALSE(entry.inMemoryConfig);
        if (!entry.source.has_value())
        {
            ADD_FAILURE();
            return;
        }
        const EMConfigSource& source = entry.source.value();
        if (source.path.filename() == "array.json" && source.arrayIndex == 1)
        {
            dupOne = &entry;
        }
        else if (source.path.filename() == "array.json" &&
                 source.arrayIndex == 2)
        {
            dupTwo = &entry;
        }
        else if (source.path.filename() == "single.json" &&
                 source.arrayIndex == 0)
        {
            single = &entry;
        }
    }

    ASSERT_NE(dupOne, nullptr);
    ASSERT_NE(dupTwo, nullptr);
    ASSERT_NE(single, nullptr);
    if (!dupOne->source.has_value())
    {
        ADD_FAILURE();
        return;
    }
    EXPECT_TRUE(dupOne->source.value().isArray);
    if (!dupTwo->source.has_value())
    {
        ADD_FAILURE();
        return;
    }
    EXPECT_TRUE(dupTwo->source.value().isArray);
    if (!single->source.has_value())
    {
        ADD_FAILURE();
        return;
    }
    EXPECT_FALSE(single->source.value().isArray);

    const auto expectedDupOneOpt = EMConfig::fromJson(firstDup);
    if (!expectedDupOneOpt.has_value())
    {
        ADD_FAILURE();
        return;
    }
    const EMConfig& expectedDupOne = expectedDupOneOpt.value();

    const auto expectedDupTwoOpt = EMConfig::fromJson(secondDup);
    if (!expectedDupTwoOpt.has_value())
    {
        ADD_FAILURE();
        return;
    }
    const EMConfig& expectedDupTwo = expectedDupTwoOpt.value();

    const auto expectedSingleOpt = EMConfig::fromJson(singleExpected);
    if (!expectedSingleOpt.has_value())
    {
        ADD_FAILURE();
        return;
    }
    const EMConfig& expectedSingle = expectedSingleOpt.value();

    const auto hydratedDupOne = config.hydrate(*dupOne);
    const auto hydratedDupTwo = config.hydrate(*dupTwo);
    const auto hydratedSingle = config.hydrate(*single);
    ASSERT_NE(hydratedDupOne, nullptr);
    ASSERT_NE(hydratedDupTwo, nullptr);
    ASSERT_NE(hydratedSingle, nullptr);
    EXPECT_NE(hydratedDupOne.get(), hydratedDupTwo.get());

    EXPECT_EQ(hydratedDupOne->toJson().dump(), expectedDupOne.toJson().dump());
    EXPECT_EQ(hydratedDupTwo->toJson().dump(), expectedDupTwo.toJson().dump());
    EXPECT_EQ(hydratedSingle->toJson().dump(), expectedSingle.toJson().dump());
}

TEST_F(ConfigurationTest, HydrationUsesCacheAfterFileRemovalAndCorruption)
{
    writeFile("cached_single.json", makeRecord("Cached Single", {"TRUE"}));
    writeFile("cached_array.json",
              nlohmann::json::array({makeRecord("Cached Array 0", {"TRUE"}),
                                     makeRecord("Cached Array 1", {"TRUE"})}));

    Configuration config({tmpDir}, std::filesystem::path{SCHEMA_DIR});
    ASSERT_EQ(config.configurations.size(), 3U);

    const EMConfigProbe* single = findByName(config, "Cached Single");
    const EMConfigProbe* arrayItem = findByName(config, "Cached Array 1");
    ASSERT_NE(single, nullptr);
    ASSERT_NE(arrayItem, nullptr);

    const auto firstSingle = config.hydrate(*single);
    const auto firstArray = config.hydrate(*arrayItem);
    ASSERT_NE(firstSingle, nullptr);
    ASSERT_NE(firstArray, nullptr);
    const std::string singleDump = firstSingle->toJson().dump();
    const std::string arrayDump = firstArray->toJson().dump();

    // Mutate/remove backing files after caching; repeated lookups must hit the
    // in-memory cache without re-reading disk.
    std::filesystem::remove(tmpDir / "cached_single.json");
    writeRawFile("cached_array.json", "{corrupted");

    const auto secondSingle = config.hydrate(*single);
    const auto secondArray = config.hydrate(*arrayItem);
    ASSERT_NE(secondSingle, nullptr);
    ASSERT_NE(secondArray, nullptr);
    EXPECT_EQ(secondSingle.get(), firstSingle.get());
    EXPECT_EQ(secondArray.get(), firstArray.get());
    EXPECT_EQ(secondSingle->toJson().dump(), singleDump);
    EXPECT_EQ(secondArray->toJson().dump(), arrayDump);
}

TEST_F(ConfigurationTest,
       HydrationHandlesMissingCorruptedChangedAndMalformedFilesGracefully)
{
    writeFile("deleted.json", makeRecord("Deleted", {"TRUE"}));
    writeFile("corrupted.json", makeRecord("Corrupted", {"TRUE"}));
    writeFile("array_shrunk.json",
              nlohmann::json::array({makeRecord("Keep 0", {"TRUE"}),
                                     makeRecord("Dropped 1", {"TRUE"})}));
    writeFile("format_flipped.json", makeRecord("Flipped", {"TRUE"}));
    writeFile("metadata_changed.json", makeRecord("Original Name", {"TRUE"}));
    writeFile("probe_changed.json", makeRecord("Probe Changed", {"TRUE"}));
    writeFile("malformed_exposes.json",
              makeRecord("Malformed Exposes", {"TRUE"}));
    writeFile("exposes_changed.json", makeRecord("Exposes Changed", {"TRUE"}));
    writeFile("probe_shape_changed.json",
              {{"Exposes", nlohmann::json::array()},
               {"Name", "Probe Shape Changed"},
               {"Probe", "TRUE"},
               {"Type", "Board"}});
    const nlohmann::json dupA = {
        {"Exposes", nlohmann::json::array({{{"Address", "0x48"},
                                            {"Bus", 1},
                                            {"Name", "Temp A"},
                                            {"Type", "TMP75"}}})},
        {"Name", "Swapped Dup"},
        {"Probe", nlohmann::json::array({"TRUE"})},
        {"Type", "Board"}};
    const nlohmann::json dupB = {
        {"Exposes", nlohmann::json::array({{{"Address", "0x49"},
                                            {"Bus", 2},
                                            {"Name", "Temp B"},
                                            {"Type", "TMP75"}}})},
        {"Name", "Swapped Dup"},
        {"Probe", nlohmann::json::array({"TRUE"})},
        {"Type", "Board"}};
    writeFile("dups_swapped.json", nlohmann::json::array({dupA, dupB}));
    writeFile("dir_instead_of_file.json",
              makeRecord("Replaced By Dir", {"TRUE"}));
    writeRawFile(
        "neg_zero.json",
        R"({"Exposes":[{"Name":"Raw","Type":"Custom","Value":-0}],"Name":"NegZero","Probe":"TRUE","Type":"Board"})");
    writeFile("fifo.json", makeRecord("Replaced By Fifo", {"TRUE"}));

    Configuration config({tmpDir}, std::filesystem::path{SCHEMA_DIR});
    ASSERT_EQ(config.configurations.size(), 15U);

    std::filesystem::remove(tmpDir / "deleted.json");
    writeRawFile("corrupted.json", "{not valid json");
    writeFile("array_shrunk.json",
              nlohmann::json::array({makeRecord("Keep 0", {"TRUE"})}));
    writeFile("format_flipped.json",
              nlohmann::json::array({makeRecord("Flipped", {"TRUE"})}));
    writeFile("metadata_changed.json", makeRecord("Different Name", {"TRUE"}));
    writeFile("probe_changed.json", makeRecord("Probe Changed", {"FALSE"}));
    writeFile("malformed_exposes.json",
              {{"Exposes", nlohmann::json::array({{{"Name", "NoType"}}})},
               {"Name", "Malformed Exposes"},
               {"Probe", nlohmann::json::array({"TRUE"})},
               {"Type", "Board"}});
    writeFile("exposes_changed.json",
              {{"Exposes", nlohmann::json::array({{{"Address", "0x48"},
                                                   {"Bus", 1},
                                                   {"Name", "Injected"},
                                                   {"Type", "TMP75"}}})},
               {"Name", "Exposes Changed"},
               {"Probe", nlohmann::json::array({"TRUE"})},
               {"Type", "Board"}});
    writeFile("probe_shape_changed.json",
              makeRecord("Probe Shape Changed", {"TRUE"}));
    writeFile("dups_swapped.json", nlohmann::json::array({dupB, dupA}));
    std::filesystem::remove(tmpDir / "dir_instead_of_file.json");
    std::filesystem::create_directories(tmpDir / "dir_instead_of_file.json");
    writeRawFile(
        "neg_zero.json",
        R"({"Exposes":[{"Name":"Raw","Type":"Custom","Value":0}],"Name":"NegZero","Probe":"TRUE","Type":"Board"})");
    std::filesystem::remove(tmpDir / "fifo.json");
    ASSERT_EQ(::mkfifo((tmpDir / "fifo.json").c_str(), 0600), 0);

    const std::vector<std::string> brokenNames = {
        "Deleted",           "Corrupted",       "Dropped 1",
        "Flipped",           "Original Name",   "Probe Changed",
        "Malformed Exposes", "Exposes Changed", "Probe Shape Changed",
        "Replaced By Dir",   "NegZero",         "Replaced By Fifo"};
    for (const auto& name : brokenNames)
    {
        SCOPED_TRACE(name);
        const EMConfigProbe* probe = findByName(config, name);
        ASSERT_NE(probe, nullptr);
        EXPECT_EQ(config.hydrate(*probe), nullptr);
    }

    for (const auto& entry : config.configurations)
    {
        if (entry.name == "Swapped Dup")
        {
            EXPECT_EQ(config.hydrate(entry), nullptr);
        }
    }
}

TEST_F(ConfigurationTest, DropsConfigurationsWithMalformedExposesAtLoadTime)
{
    writeFile("bad_single.json",
              {{"Exposes", nlohmann::json::array({{{"Name", "MissingType"}}})},
               {"Name", "Bad Single"},
               {"Probe", "TRUE"},
               {"Type", "Board"}});
    writeFile("bad_array.json",
              nlohmann::json::array(
                  {{{"Exposes", nlohmann::json::array({{{"Type", "TMP75"}}})},
                    {"Name", "Bad Array Entry"},
                    {"Probe", "TRUE"},
                    {"Type", "Board"}},
                   makeRecord("Valid Entry", {"TRUE"})}));
    writeFile("bad_extra.json",
              {{"Exposes", nlohmann::json::array()},
               {"Extra", nlohmann::json::array()},
               {"Name", "Bad Extra"},
               {"Probe", "TRUE"},
               {"Type", "Board"}});

    Configuration config({tmpDir}, std::filesystem::path{SCHEMA_DIR});

    ASSERT_EQ(config.configurations.size(), 1U);
    EXPECT_EQ(config.configurations.at(0).name, "Valid Entry");
}

TEST_F(ConfigurationTest, IgnoresNonRegularFifoDuringLoad)
{
    writeFile("valid.json", makeRecord("Valid Regular", {"TRUE"}));
    ASSERT_EQ(::mkfifo((tmpDir / "startup_fifo.json").c_str(), 0600), 0);

    Configuration config({tmpDir}, std::filesystem::path{SCHEMA_DIR});

    ASSERT_EQ(config.configurations.size(), 1U);
    EXPECT_EQ(config.configurations.at(0).name, "Valid Regular");
}

static std::string hexDigest(const std::array<uint8_t, 32>& digest)
{
    std::ostringstream oss;
    oss << std::hex << std::setfill('0');
    for (uint8_t byte : digest)
    {
        oss << std::setw(2) << static_cast<unsigned>(byte);
    }
    return oss.str();
}

TEST(Sha256Test, MatchesFipsVectors)
{
    EXPECT_EQ(
        hexDigest(sha256("")),
        "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    EXPECT_EQ(
        hexDigest(sha256("abc")),
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    EXPECT_EQ(
        hexDigest(sha256(std::string(55, 'a'))),
        "9f4390f8d30c2dd92ec9f095b65e2b9ae9b0a925a5258e241c9f1e910f734318");
    EXPECT_EQ(
        hexDigest(sha256(std::string(56, 'a'))),
        "b35439a4ac6f0948b6d6f9e3c6af0f5f590ce20f1bde7090ef7970686ec6738a");
    EXPECT_EQ(
        hexDigest(sha256(std::string(64, 'b'))),
        "a0fab1377f49a759b57f63318262ebe89fabfc990e8e93ceac2984561482b9d4");
    EXPECT_EQ(
        hexDigest(sha256(std::string(128, 'd'))),
        "313b12776b3e879ea9b3fc3c552ad0027813fca83e8d1aa1d03ef883f6639e69");
}
