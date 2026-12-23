#pragma once

#include "config_pointer.hpp"
#include "em_config.hpp"
#include "system_configuration.hpp"

#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>

#include <filesystem>
#include <map>
#include <memory>
#include <unordered_set>
#include <utility>
#include <vector>

class Configuration
{
  public:
    using ConfigCacheKey = std::pair<std::filesystem::path, size_t>;

    explicit Configuration(
        const std::vector<std::filesystem::path>& configurationDirectories,
        const std::filesystem::path& schemaDirectory);
    std::shared_ptr<const EMConfig> hydrate(
        const EMConfigProbe& probe) noexcept;
    size_t getDiskHydrationAttempts() const
    {
        return diskHydrationAttempts;
    }

    std::unordered_set<std::string> probeInterfaces;
    std::vector<EMConfigProbe> configurations;

    const std::filesystem::path schemaDirectory;

  protected:
    void loadConfigurations();
    void filterProbeInterfaces();

  private:
    void loadSingleConfigFile(const std::filesystem::path& jsonPath,
                              const nlohmann::json& schema);
    std::vector<std::filesystem::path> configurationDirectories;
    std::map<ConfigCacheKey, std::shared_ptr<const EMConfig>> hydratedCache;
    size_t diskHydrationAttempts = 0;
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

bool validateJson(const nlohmann::json& schemaFile,
                  const nlohmann::json& input);
