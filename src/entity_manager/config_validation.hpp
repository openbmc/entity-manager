// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <nlohmann/json.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace config_validation
{

struct Error
{
    std::string path;
    std::string message;
};

// Compiles a schema once for validation of multiple configuration documents.
// Relative references are resolved within the directory of the root schema.
class Validator
{
  public:
    explicit Validator(const std::filesystem::path& schemaPath);

    // A schema file whose root holds only $defs accepts any document, so a
    // record is checked against one definition by reference, for example
    // "exposes_record.json#/$defs/EMExposesElement".
    Validator(const std::filesystem::path& schemaDirectory,
              const std::string& reference);
    ~Validator();

    Validator(const Validator&) = delete;
    Validator& operator=(const Validator&) = delete;

    bool validate(const nlohmann::json& document,
                  std::vector<Error>* errors = nullptr) const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

// Parse JSON documents with the same comment support as Entity Manager.
nlohmann::json loadJson(const std::filesystem::path& path);

} // namespace config_validation
