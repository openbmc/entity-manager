#include "configuration.hpp"

#include "em_config.hpp"
#include "perform_probe.hpp"
#include "probe_lexer.hpp"
#include "sha256.hpp"
#include "utils.hpp"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <nlohmann/json.hpp>
#include <phosphor-logging/lg2.hpp>
#include <valijson/adapters/nlohmann_json_adapter.hpp>
#include <valijson/schema.hpp>
#include <valijson/schema_parser.hpp>
#include <valijson/validator.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#ifdef __GLIBC__
#include <malloc.h>
#endif

namespace
{
struct UniqueFd
{
    int fd = -1;

    explicit UniqueFd(int descriptor) : fd(descriptor) {}
    ~UniqueFd()
    {
        if (fd >= 0)
        {
            ::close(fd);
        }
    }

    UniqueFd(const UniqueFd&) = delete;
    UniqueFd& operator=(const UniqueFd&) = delete;
    UniqueFd(UniqueFd&&) = delete;
    UniqueFd& operator=(UniqueFd&&) = delete;
};

std::optional<std::string> readRegularFile(
    const std::filesystem::path& filePath,
    std::optional<uint64_t> expectedSize = std::nullopt)
{
    try
    {
        // Open non-blocking so a FIFO without a writer cannot stall io.run(),
        // then verify and read strictly through the same file descriptor.
        UniqueFd file(
            ::open(filePath.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC));
        if (file.fd < 0)
        {
            lg2::error("unable to open {PATH}: {ERR}", "PATH",
                       filePath.string(), "ERR", std::strerror(errno));
            return std::nullopt;
        }

        struct stat st{};
        if (::fstat(file.fd, &st) != 0)
        {
            lg2::error("unable to stat {PATH}: {ERR}", "PATH",
                       filePath.string(), "ERR", std::strerror(errno));
            return std::nullopt;
        }
        if (!S_ISREG(st.st_mode))
        {
            lg2::error("ignoring non-regular configuration file {PATH}", "PATH",
                       filePath.string());
            return std::nullopt;
        }
        if (expectedSize.has_value() &&
            (st.st_size < 0 ||
             static_cast<uint64_t>(st.st_size) != *expectedSize))
        {
            lg2::error("Configuration file size changed in {PATH} before "
                       "hydration",
                       "PATH", filePath.string());
            return std::nullopt;
        }

        std::string content;
        if (st.st_size > 0 &&
            static_cast<uint64_t>(st.st_size) <=
                static_cast<uint64_t>(std::numeric_limits<size_t>::max()))
        {
            content.reserve(static_cast<size_t>(st.st_size));
        }

        std::array<char, 8192> buffer{};
        while (true)
        {
            size_t toRead = buffer.size();
            if (expectedSize.has_value())
            {
                if (content.size() > *expectedSize)
                {
                    lg2::error("Configuration file grew in {PATH} during "
                               "hydration",
                               "PATH", filePath.string());
                    return std::nullopt;
                }
                const uint64_t remaining = *expectedSize - content.size();
                const uint64_t limit =
                    (remaining < std::numeric_limits<uint64_t>::max())
                        ? (remaining + 1U)
                        : remaining;
                toRead = static_cast<size_t>(
                    std::min<uint64_t>(buffer.size(), limit));
            }

            const ssize_t bytesRead = ::read(file.fd, buffer.data(), toRead);
            if (bytesRead > 0)
            {
                if (expectedSize.has_value() &&
                    static_cast<uint64_t>(bytesRead) >
                        (*expectedSize - content.size()))
                {
                    lg2::error("Configuration file grew in {PATH} during "
                               "hydration",
                               "PATH", filePath.string());
                    return std::nullopt;
                }
                content.append(buffer.data(), static_cast<size_t>(bytesRead));
                continue;
            }
            if (bytesRead == 0)
            {
                if (expectedSize.has_value() && content.size() != *expectedSize)
                {
                    lg2::error("Configuration file size changed in {PATH} "
                               "during hydration",
                               "PATH", filePath.string());
                    return std::nullopt;
                }
                return content;
            }
            if (errno == EINTR)
            {
                continue;
            }
            lg2::error("error reading {PATH}: {ERR}", "PATH", filePath.string(),
                       "ERR", std::strerror(errno));
            return std::nullopt;
        }
    }
    catch (const std::exception& except)
    {
        lg2::error("error reading {PATH}: {ERR}", "PATH", filePath.string(),
                   "ERR", except.what());
        return std::nullopt;
    }
}

std::optional<nlohmann::json> parseJsonText(
    const std::string& rawBytes, const std::filesystem::path& jsonPath)
{
    try
    {
        auto data = nlohmann::json::parse(rawBytes, nullptr, false, true);
        if (data.is_discarded())
        {
            lg2::error("syntax error in {PATH}", "PATH", jsonPath.string());
            return std::nullopt;
        }
        return data;
    }
    catch (const std::exception& except)
    {
        lg2::error("error parsing {PATH}: {ERR}", "PATH", jsonPath.string(),
                   "ERR", except.what());
        return std::nullopt;
    }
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

void Configuration::loadSingleConfigFile(const std::filesystem::path& jsonPath,
                                         const nlohmann::json& schema)
{
    auto rawBytes = readRegularFile(jsonPath);
    if (!rawBytes.has_value())
    {
        return;
    }

    auto data = parseJsonText(*rawBytes, jsonPath);
    if (!data.has_value())
    {
        return;
    }

    if (ENABLE_RUNTIME_VALIDATE_JSON && !validateJson(schema, *data))
    {
        lg2::error("Error validating {PATH}", "PATH", jsonPath.string());
        return;
    }

    // Hash the exact validated raw file bytes once per file so hydration
    // rejects any byte drift (including signed -0 vs unsigned 0).
    const uint64_t fileSize = static_cast<uint64_t>(rawBytes->size());
    const EMConfigDigest fileDigest = sha256(*rawBytes);
    rawBytes.reset();

    auto recordEntry =
        [&](const nlohmann::json& entry, size_t arrayIndex, bool isArray) {
            auto optConfig = EMConfig::fromJson(entry);
            if (!optConfig.has_value())
            {
                return;
            }
            configurations.emplace_back(EMConfigProbe::fromParsed(
                std::move(optConfig.value()),
                EMConfigSource{jsonPath, arrayIndex, isArray, fileSize,
                               fileDigest}));
        };

    if (data->type() == nlohmann::json::value_t::array)
    {
        for (size_t i = 0; i < data->size(); ++i)
        {
            recordEntry((*data)[i], i, true);
        }
    }
    else
    {
        recordEntry(*data, 0, false);
    }
}

static std::optional<EMConfig> loadConfigFromSource(
    const EMConfigSource& source, const EMConfigProbe& probe)
{
    auto rawBytes = readRegularFile(source.path, source.expectedSize);
    if (!rawBytes.has_value())
    {
        return std::nullopt;
    }

    if (sha256(*rawBytes) != source.digest)
    {
        lg2::error(
            "Configuration file content changed in {PATH} before hydration",
            "PATH", source.path.string());
        return std::nullopt;
    }

    auto data = parseJsonText(*rawBytes, source.path);
    if (!data.has_value())
    {
        return std::nullopt;
    }

    const nlohmann::json* target = &(*data);
    if (source.isArray)
    {
        if (!data->is_array() || source.arrayIndex >= data->size())
        {
            lg2::error("Invalid array index {INDEX} in {PATH} during hydration",
                       "INDEX", source.arrayIndex, "PATH",
                       source.path.string());
            return std::nullopt;
        }
        target = &(*data)[source.arrayIndex];
    }
    else if (data->is_array() || source.arrayIndex != 0)
    {
        lg2::error("Configuration {PATH} format changed before hydration",
                   "PATH", source.path.string());
        return std::nullopt;
    }

    std::optional<EMConfig> optConfig = EMConfig::fromJson(*target);
    if (!optConfig.has_value())
    {
        lg2::error("Failed to parse configuration '{NAME}' from {PATH}", "NAME",
                   probe.name, "PATH", source.path.string());
        return std::nullopt;
    }

    return optConfig;
}

std::shared_ptr<const EMConfig> Configuration::hydrate(
    const EMConfigProbe& probe) noexcept
{
    if (probe.inMemoryConfig)
    {
        return probe.inMemoryConfig;
    }

    try
    {
        if (!probe.source.has_value())
        {
            lg2::error(
                "Configuration '{NAME}' has no source location to hydrate",
                "NAME", probe.name);
            return nullptr;
        }

        const EMConfigSource& source = *probe.source;
        const ConfigCacheKey cacheKey{source.path, source.arrayIndex};
        if (auto it = hydratedCache.find(cacheKey); it != hydratedCache.end())
        {
            return it->second;
        }

        ++diskHydrationAttempts;
        std::optional<EMConfig> optConfig = loadConfigFromSource(source, probe);
        if (!optConfig.has_value())
        {
            return nullptr;
        }

        auto hydrated = std::make_shared<const EMConfig>(std::move(*optConfig));
        hydratedCache.emplace(cacheKey, hydrated);
        return hydrated;
    }
    catch (const std::exception& except)
    {
        try
        {
            const std::string path =
                probe.source.has_value() ? probe.source->path.string() : "";
            lg2::error(
                "Error hydrating configuration '{NAME}' from {PATH}: {ERR}",
                "NAME", probe.name, "PATH", path, "ERR", except.what());
        }
        catch (...)
        {
            return nullptr;
        }
        return nullptr;
    }
    catch (...)
    {
        return nullptr;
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

    {
        nlohmann::json schema;

        if constexpr (ENABLE_RUNTIME_VALIDATE_JSON)
        {
            std::ifstream schemaStream(schemaDirectory / "global.json");
            if (!schemaStream.good())
            {
                lg2::error(
                    "Cannot open schema file,  cannot validate JSON, exiting");
                std::exit(EXIT_FAILURE);
                return;
            }
            schema = nlohmann::json::parse(schemaStream, nullptr, false, true);
            if (schema.is_discarded())
            {
                lg2::error(
                    "Illegal schema file detected, cannot validate JSON, exiting");
                std::exit(EXIT_FAILURE);
                return;
            }
        }

        for (auto& jsonPath : jsonPaths)
        {
            loadSingleConfigFile(jsonPath, schema);
        }
    }

    configurations.shrink_to_fit();

#ifdef __GLIBC__
    malloc_trim(0);
#endif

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

// validates a given input(configuration) with a given json schema file.
bool validateJson(const nlohmann::json& schemaFile, const nlohmann::json& input)
{
    valijson::Schema schema;
    valijson::SchemaParser parser;
    valijson::adapters::NlohmannJsonAdapter schemaAdapter(schemaFile);
    parser.populateSchema(schemaAdapter, schema);
    valijson::Validator validator;
    valijson::adapters::NlohmannJsonAdapter targetAdapter(input);
    return validator.validate(schema, targetAdapter, nullptr);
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
