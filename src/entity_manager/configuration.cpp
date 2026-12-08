#include "configuration.hpp"

#include "config_validation.hpp"
#include "em_config.hpp"
#include "perform_probe.hpp"
#include "probe_lexer.hpp"
#include "utils.hpp"

#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace
{

// Valid or not is logged here so the caller only decides whether to skip.
bool isValidConfigFile(const config_validation::Validator& validator,
                       const nlohmann::json& data,
                       const std::filesystem::path& jsonPath)
{
    try
    {
        // Without a results object valijson stops at the first failed
        // constraint, so the second pass that checks every constraint is
        // paid by a file already known to be invalid.
        if (validator.validate(data))
        {
            return true;
        }
        std::vector<config_validation::Error> errors;
        validator.validate(data, &errors);
        lg2::error("Error validating {PATH}: {ERROR} at {POINTER}", "PATH",
                   jsonPath.string(), "ERROR",
                   errors.empty() ? std::string() : errors.front().message,
                   "POINTER",
                   errors.empty() ? std::string() : errors.front().path);
    }
    catch (const std::exception& e)
    {
        // A pattern the regex engine rejects throws on the first document
        // only, so one broken schema must skip the file rather than stop the
        // daemon.
        lg2::error("Cannot validate {PATH}: {ERROR}", "PATH", jsonPath.string(),
                   "ERROR", std::string(e.what()));
    }
    return false;
}

} // namespace

Configuration::Configuration(
    const std::vector<std::filesystem::path>& configurationDirectories,
    const std::filesystem::path& schemaDirectory) :
    schemaDirectory(schemaDirectory),
    configurationDirectories(configurationDirectories)
{
    loadConfigurations();
    filterProbeInterfaces();
}

// Overrides are applied to records of other configurations, so one that the
// schema forbids must not get that far, whether or not the whole file was
// validated.
bool Configuration::overridesAreValid(const nlohmann::json& config,
                                      const std::filesystem::path& jsonPath)
{
    auto found = config.find("Overrides");
    if (!config.is_object() || found == config.end())
    {
        return true;
    }
    try
    {
        if (!overridesValidator)
        {
            overridesValidator = std::make_unique<config_validation::Validator>(
                schemaDirectory, "platform/overrides.json#/$defs/Override");
        }
    }
    catch (const std::exception& e)
    {
        lg2::error("Cannot compile the schema of Overrides: {ERROR}", "ERROR",
                   std::string(e.what()));
        return false;
    }
    if (!found->is_array())
    {
        lg2::error("'Overrides' of {PATH} is not an array", "PATH",
                   jsonPath.string());
        return false;
    }
    return std::ranges::all_of(*found, [&](const nlohmann::json& item) {
        return isValidConfigFile(*overridesValidator, item, jsonPath);
    });
}

void Configuration::loadSingleConfigFile(
    const std::filesystem::path& jsonPath,
    const config_validation::Validator* validator)
{
    std::ifstream jsonStream(jsonPath.c_str());
    if (!jsonStream.good())
    {
        lg2::error("unable to open {PATH}", "PATH", jsonPath.string());
        return;
    }
    auto data = nlohmann::json::parse(jsonStream, nullptr, false, true);
    if (data.is_discarded())
    {
        lg2::error("syntax error in {PATH}", "PATH", jsonPath.string());
        return;
    }

    if (validator != nullptr && !isValidConfigFile(*validator, data, jsonPath))
    {
        return;
    }

    if (data.type() == nlohmann::json::value_t::array)
    {
        for (auto& d : data)
        {
            if (!overridesAreValid(d, jsonPath))
            {
                continue;
            }
            auto optConfig = EMConfig::fromJson(d);
            if (optConfig.has_value())
            {
                configurations.emplace_back(std::move(optConfig.value()));
            }
        }
    }
    else
    {
        if (!overridesAreValid(data, jsonPath))
        {
            return;
        }
        auto optConfig = EMConfig::fromJson(data);
        if (optConfig.has_value())
        {
            configurations.emplace_back(std::move(optConfig.value()));
        }
    }
}

void Configuration::loadConfigurations()
{
    const auto start = std::chrono::steady_clock::now();

    // find configuration files
    std::vector<std::filesystem::path> jsonPaths;
    if (!findFiles(configurationDirectories, R"(.*\.json)", jsonPaths))
    {
        for (const auto& configurationDirectory : configurationDirectories)
        {
            lg2::error("Unable to find any configuration files in {DIR}", "DIR",
                       configurationDirectory);
        }
        return;
    }

    std::unique_ptr<config_validation::Validator> validator;

    if constexpr (ENABLE_RUNTIME_VALIDATE_JSON)
    {
        try
        {
            validator = std::make_unique<config_validation::Validator>(
                schemaDirectory / "global.json");
        }
        catch (const std::exception& e)
        {
            lg2::error(
                "Cannot compile schema file, cannot validate JSON, exiting: {ERROR}",
                "ERROR", std::string(e.what()));
            std::exit(EXIT_FAILURE);
            return;
        }
    }

    for (auto& jsonPath : jsonPaths)
    {
        loadSingleConfigFile(jsonPath, validator.get());
    }

    const auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - start)
                              .count();

    lg2::debug(
        "Finished loading {NCONFIGS} json configuration(s) from {NFILES} file(s) in {MILLIS}ms",
        "NCONFIGS", configurations.size(), "NFILES", jsonPaths.size(), "MILLIS",
        duration);
}

// Iterate over new configuration and erase items from old configuration.
void deriveNewConfiguration(const SystemConfiguration& oldConfiguration,
                            SystemConfiguration& newConfiguration)
{
    lg2::debug("deriving new configuration");

    for (auto it = newConfiguration.begin(); it != newConfiguration.end();)
    {
        auto findKey = oldConfiguration.find(it->first);
        if (findKey != oldConfiguration.end())
        {
            it = newConfiguration.erase(it);
        }
        else
        {
            it++;
        }
    }
}

// Extract the D-Bus interfaces to probe from the JSON config files.
void Configuration::filterProbeInterfaces()
{
    for (auto it = configurations.begin(); it != configurations.end();)
    {
        for (const probe::Token& token : it->probeTokens)
        {
            // Only D-Bus probes name an interface to collect.
            if (token.dbus.has_value())
            {
                probeInterfaces.emplace(token.dbus->interface);
            }
        }
        it++;
    }

    lg2::debug("Done filtering {N} probe interfaces from configurations", "N",
               probeInterfaces.size());
}
