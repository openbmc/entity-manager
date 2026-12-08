#pragma once

#include "config_pointer.hpp"
#include "config_validation.hpp"
#include "em_config.hpp"
#include "system_configuration.hpp"

#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>

#include <memory>
#include <unordered_set>
#include <vector>

class Configuration
{
  public:
    explicit Configuration(
        const std::vector<std::filesystem::path>& configurationDirectories,
        const std::filesystem::path& schemaDirectory);
    std::unordered_set<std::string> probeInterfaces;
    std::vector<EMConfig> configurations;

  protected:
    void loadConfigurations();
    void filterProbeInterfaces();

  private:
    void loadSingleConfigFile(const std::filesystem::path& jsonPath);
    bool overridesAreValid(const nlohmann::json& config,
                           const std::filesystem::path& jsonPath);

    const std::filesystem::path schemaDirectory;
    // Load the schema lazily so systems without Overrides do not need it.
    std::unique_ptr<config_validation::Validator> overridesValidator;
    std::vector<std::filesystem::path> configurationDirectories;
};

template <typename JsonType>
bool setJsonFromPointer(const ConfigPointer& configPtr, const JsonType& value,
                        SystemConfiguration& systemConfiguration)
{
    try
    {
        return configPtr.write(value, systemConfiguration);
    }
    catch (const nlohmann::json::out_of_range&)
    {
        return false;
    }
}

void deriveNewConfiguration(const SystemConfiguration& oldConfiguration,
                            SystemConfiguration& newConfiguration);
