// SPDX-License-Identifier: Apache-2.0
#include "config_validation.hpp"

#include <sched.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <mutex>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace
{

void info(const std::string& msg)
{
    std::cout << msg << std::endl;
}
void error(const std::string& msg)
{
    std::cerr << msg << std::endl;
}

struct Options
{
    fs::path schema = fs::path(EM_SOURCE_ROOT) / "schemas/global.json";
    fs::path configDirectory = fs::path(EM_SOURCE_ROOT) / "configurations";
    std::vector<fs::path> configs;
    bool keepGoing = false;
    bool verbose = false;
    bool showHelp = false;
    std::optional<size_t> threads;
};

void printUsage()
{
    info(
        "Usage: validate-configs [options]\n"
        "  -s, --schema FILE          Root JSON schema\n"
        "  -c, --config FILE          Configuration (repeatable; defaults to all)\n"
        "  -k, --continue             Continue after a validation failure\n"
        "  -v, --verbose              Print validation details\n"
        "  -t, --threads COUNT        Override available CPU count\n"
        "  -h, --help                 Show this help");
}

Options parseOptions(std::span<char*> arguments)
{
    Options options;
    for (size_t index = 1; index < arguments.size(); ++index)
    {
        std::string_view argument(arguments[index]);
        if (argument == "-h" || argument == "--help")
        {
            options.showHelp = true;
            return options;
        }
        if (argument == "-k" || argument == "--continue")
        {
            options.keepGoing = true;
            continue;
        }
        if (argument == "-v" || argument == "--verbose")
        {
            options.verbose = true;
            continue;
        }
        if (argument != "-s" && argument != "--schema" && argument != "-c" &&
            argument != "--config" && argument != "-t" &&
            argument != "--threads")
        {
            throw std::invalid_argument(
                "Unknown option: " + std::string(argument));
        }
        if (index + 1 >= arguments.size())
        {
            throw std::invalid_argument(
                "Missing value for " + std::string(argument));
        }
        std::string_view value(arguments[++index]);
        if (argument == "-s" || argument == "--schema")
        {
            options.schema = value;
        }
        else if (argument == "-c" || argument == "--config")
        {
            options.configs.emplace_back(value);
        }
        else
        {
            size_t count = 0;
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-pointer-arithmetic)
            const char* last = value.data() + value.size();
            auto [end, error] = std::from_chars(value.data(), last, count);
            if (error != std::errc() || end != last || count == 0)
            {
                throw std::invalid_argument(
                    "Invalid thread count: " + std::string(value));
            }
            options.threads = count;
        }
    }
    return options;
}

std::vector<fs::path> findConfigs(const fs::path& directory)
{
    std::vector<fs::path> configs;
    for (const auto& entry : fs::recursive_directory_iterator(directory))
    {
        if (entry.is_regular_file() && entry.path().extension() == ".json")
        {
            configs.push_back(entry.path());
        }
    }
    std::ranges::sort(configs);
    return configs;
}

size_t availableCpus()
{
    cpu_set_t cpus;
    CPU_ZERO(&cpus);
    if (sched_getaffinity(0, sizeof(cpus), &cpus) == 0)
    {
        return std::max(1, CPU_COUNT(&cpus));
    }
    return std::max(1U, std::thread::hardware_concurrency());
}

size_t defaultThreadCount()
{
    // benchmark results show that additional threads beyond this number provide
    // little benefit.
    return std::min(availableCpus(), 16UL);
}

struct Result
{
    bool valid = false;
    std::vector<config_validation::Error> errors;
    std::string failure;
};

struct WorkerState
{
    WorkerState(const Options& options,
                const config_validation::Validator& validator,
                std::vector<Result>& results) :
        options(options), validator(validator), results(results),
        stopAfter(options.configs.size())
    {}

    const Options& options;
    const config_validation::Validator& validator;
    std::vector<Result>& results;

    // index of the next config to be checked
    std::atomic_size_t next{0};

    // holds the current lowest failing index, workers stop after it
    std::atomic_size_t stopAfter;

    std::mutex errorMutex;
    std::exception_ptr error;
};

void requestStop(WorkerState& state, size_t index)
{
    if (state.options.keepGoing)
    {
        return;
    }
    size_t current = state.stopAfter.load();
    while (index < current &&
           !state.stopAfter.compare_exchange_weak(current, index))
    {}
}

void validateWorker(WorkerState& state)
{
    try
    {
        config_validation::Session session(state.validator);
        while (true)
        {
            size_t index = state.next.fetch_add(1);
            if (index >= state.options.configs.size() ||
                index > state.stopAfter.load())
            {
                break;
            }
            Result& result = state.results[index];
            try
            {
                nlohmann::json document =
                    config_validation::loadJson(state.options.configs[index]);
                result.valid = session.validate(
                    document, state.options.verbose ? &result.errors : nullptr);
            }
            catch (const std::exception& error)
            {
                result.failure = error.what();
                requestStop(state, index);
                continue;
            }
            if (!result.valid)
            {
                requestStop(state, index);
            }
        }
    }
    catch (...)
    {
        std::lock_guard lock(state.errorMutex);
        if (!state.error)
        {
            state.error = std::current_exception();
        }
    }
}

std::vector<Result> validateConfigs(
    const Options& options, const config_validation::Validator& validator)
{
    std::vector<Result> results(options.configs.size());
    const size_t workerCount = std::min(
        options.configs.size(), options.threads.value_or(defaultThreadCount()));
    WorkerState state(options, validator, results);
    // jthread joins on destruction, including when thread creation fails.
    std::vector<std::jthread> workers;
    workers.reserve(workerCount);
    for (size_t i = 0; i < workerCount; ++i)
    {
        workers.emplace_back(validateWorker, std::ref(state));
    }
    workers.clear(); // Join before inspecting errors or returning results.
    if (state.error)
    {
        std::rethrow_exception(state.error);
    }
    return results;
}

int reportResults(const Options& options, const std::vector<Result>& results)
{
    bool failed = false;
    for (size_t index = 0; index < options.configs.size(); ++index)
    {
        const fs::path& path = options.configs[index];
        const Result& result = results[index];
        if (!result.failure.empty())
        {
            failed = true;
            error("Failed to validate configuration " + path.string() + ": " +
                  result.failure);
            if (!options.keepGoing)
            {
                break;
            }
            continue;
        }
        if (!result.valid)
        {
            failed = true;
            error("Configuration " + path.string() + " failed validation");
            if (options.verbose)
            {
                for (const auto& err : result.errors)
                {
                    error("Validation error in " + path.string() + " at " +
                          err.path + ": " + err.message);
                }
            }
            if (!options.keepGoing)
            {
                break;
            }
        }
    }
    info("checked " + std::to_string(options.configs.size()) +
         " configuration files");
    return failed ? 1 : 0;
}

int run(std::span<char*> arguments)
{
    Options options = parseOptions(arguments);
    if (options.showHelp)
    {
        printUsage();
        return 0;
    }
    config_validation::Validator validator(options.schema);
    if (options.configs.empty())
    {
        options.configs = findConfigs(options.configDirectory);
    }

    // Collect before printing so diagnostics remain in configuration order.
    auto results = validateConfigs(options, validator);
    return reportResults(options, results);
}

} // namespace

int main(int argc, char* argv[])
{
    try
    {
        return run({argv, static_cast<size_t>(argc)});
    }
    catch (const std::exception& err)
    {
        error("validate-configs: " + std::string(err.what()));
        return 2;
    }
}
