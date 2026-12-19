#include "utils.hpp"

#include "../dbus_util.hpp"
#include "../utils.hpp"
#include "../variant_visitors.hpp"
#include "expression.hpp"

#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/bus/match.hpp>

#include <cmath>
#include <fstream>
#include <limits>
#include <regex>

namespace em_utils
{

constexpr const char* templateChar = "$";

bool fwVersionIsSame(const std::filesystem::path& configurationOutDir,
                     const std::filesystem::path& versionHashFile)
{
    std::ifstream version(versionFile);
    if (!version.good())
    {
        lg2::error("Can't read {PATH}", "PATH", versionFile);
        return false;
    }

    std::string versionData;
    std::string line;
    while (std::getline(version, line))
    {
        versionData += line;
    }

    std::string expectedHash =
        std::to_string(std::hash<std::string>{}(versionData));

    std::error_code ec;
    std::filesystem::create_directory(configurationOutDir, ec);

    if (ec)
    {
        lg2::error("could not create directory {DIR}", "DIR",
                   configurationOutDir);
        return false;
    }

    std::ifstream hashFile(versionHashFile);
    if (hashFile.good())
    {
        std::string hashString;
        hashFile >> hashString;

        if (expectedHash == hashString)
        {
            return true;
        }
        hashFile.close();
    }

    std::ofstream output(versionHashFile);
    output << expectedHash;
    return false;
}

void handleLeftOverTemplateVars(nlohmann::json& value)
{
    nlohmann::json::object_t* objPtr =
        value.get_ptr<nlohmann::json::object_t*>();
    if (objPtr != nullptr)
    {
        handleLeftOverTemplateVars(*objPtr);
        return;
    }

    nlohmann::json::array_t* arrPtr = value.get_ptr<nlohmann::json::array_t*>();
    if (arrPtr != nullptr)
    {
        handleLeftOverTemplateVars(*arrPtr);
        return;
    }

    std::string* strPtr = value.get_ptr<std::string*>();
    if (strPtr == nullptr)
    {
        return;
    }
    handleLeftOverTemplateVars(*strPtr);
}

void handleLeftOverTemplateVars(nlohmann::json::object_t& value)
{
    for (auto& nextLayer : value)
    {
        handleLeftOverTemplateVars(nextLayer.second);
    }
}

void handleLeftOverTemplateVars(nlohmann::json::array_t& value)
{
    for (auto& nextLayer : value)
    {
        handleLeftOverTemplateVars(nextLayer);
    }
}

// @brief    finds a template var in a string
// @returns  subrange where the template var was found
// @returns  std::nullopt  if no template var was found
static std::optional<std::ranges::subrange<std::string::const_iterator>>
    findLeftOverTemplateVar(std::string& value)
{
    // Walking through the string to find $<templateVar>
    const std::ranges::subrange<std::string::const_iterator> findStart =
        iFindFirst(value, std::string_view(templateChar));

    if (!findStart)
    {
        return std::nullopt;
    }

    const std::ranges::subrange<std::string::const_iterator> searchRange(
        findStart.end(), value.end());

    const std::ranges::subrange<std::string::const_iterator> findSpace =
        iFindFirst(searchRange, " ");

    // No space means the template var spans to the end of
    // of the keyPair value, otherwise a space marks the end

    return std::ranges::subrange<std::string::const_iterator>(
        findStart.begin(), (findSpace) ? findSpace.begin() : value.end());
}

static bool handleLeftOverTemplateVarOnce(std::string& value)
{
    const std::optional<std::ranges::subrange<std::string::const_iterator>> tv =
        findLeftOverTemplateVar(value);

    if (!tv.has_value())
    {
        return false;
    }

    lg2::error(
        "There's still template variable {VAR} un-replaced. Removing it from the string.\n",
        "VAR", tv.value());
    value.erase(tv.value().begin(), tv.value().end());

    return true;
}

void handleLeftOverTemplateVars(std::string& value)
{
    while (handleLeftOverTemplateVarOnce(value))
    {}
}

// Replaces the template character like the other version of this function,
// but checks all properties on all interfaces provided to do the substitution
// with.
std::optional<std::string> templateCharReplace(
    nlohmann::json& value, const DBusObject& object, const size_t index,
    const std::optional<std::string>& replaceStr, bool handleLeftOver)
{
    for (const auto& [_, interface] : object)
    {
        auto ret = templateCharReplace(value, interface, index, replaceStr);
        if (ret)
        {
            if (handleLeftOver)
            {
                handleLeftOverTemplateVars(value);
            }
            return ret;
        }
    }
    if (handleLeftOver)
    {
        handleLeftOverTemplateVars(value);
    }
    return std::nullopt;
}

static bool templateCharReplaceOneProperty(
    std::string& str, const std::string& propName,
    const DBusValueVariant& propValue, std::optional<std::string>& ret)
{
    std::string templateName = templateChar + propName;
    std::ranges::subrange<std::string::const_iterator> find =
        iFindFirst(str, templateName);
    if (!find)
    {
        return false;
    }

    size_t start = find.begin() - str.begin();

    // check for additional operations
    if ((start == 0U) && find.end() == str.end())
    {
        str = std::visit(VariantToStringVisitor(), propValue);
        return true;
    }

    constexpr const std::array<char, 5> mathChars = {'+', '-', '%', '*', '/'};
    size_t nextItemIdx = start + templateName.size() + 1;

    if (nextItemIdx >= str.size() ||
        std::find(mathChars.begin(), mathChars.end(), str.at(nextItemIdx)) ==
            mathChars.end())
    {
        std::string val = std::visit(VariantToStringVisitor(), propValue);
        iReplaceAll(str, templateName, val);
        return false;
    }

    // save the prefix
    std::string prefix = str.substr(0, start);

    // operate on the rest
    std::string end = str.substr(nextItemIdx);

    std::vector<std::string> splitResult = split(end, ' ');

    // need at least 1 operation and number
    if (splitResult.size() < 2)
    {
        lg2::error("Syntax error on template replacement of {STR}", "STR", str);
        for (const std::string& data : splitResult)
        {
            lg2::error("{SPLIT} ", "SPLIT", data);
        }
        lg2::error("");
        return false;
    }

    std::optional<expression::Integer> number = std::visit(
        [](const auto& value) -> std::optional<expression::Integer> {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_floating_point_v<T>)
            {
                if (!std::isfinite(value) ||
                    value < -std::ldexp(1.0,
                                        std::numeric_limits<int64_t>::digits) ||
                    value >=
                        std::ldexp(1.0, std::numeric_limits<uint64_t>::digits))
                {
                    return std::nullopt;
                }
                if (value < 0)
                {
                    return expression::Integer(static_cast<int64_t>(value));
                }
                return expression::Integer(static_cast<uint64_t>(value));
            }
            else if constexpr (std::is_integral_v<T>)
            {
                return expression::Integer(value);
            }
            return std::nullopt;
        },
        propValue);
    if (!number)
    {
        lg2::error("Invalid template expression value for {PROPERTY}",
                   "PROPERTY", propName);
        return false;
    }
    auto exprBegin = splitResult.begin();
    auto exprEnd = splitResult.end();

    auto result = expression::evaluate(*number, exprBegin, exprEnd);
    if (!result)
    {
        return false;
    }

    std::string replaced(find.begin(), find.end());
    while (exprBegin != exprEnd)
    {
        replaced.append(" ").append(*exprBegin++);
    }
    ret = replaced;

    std::string replacement = prefix + result->str();
    while (exprEnd != splitResult.end())
    {
        replacement.append(" ").append(*exprEnd++);
    }
    str = replacement;
    return false;
}

static std::optional<DBusValueVariant> templateCharReplaceLoop(
    std::string& str, const DBusInterface& interface,
    std::optional<std::string>& ret)
{
    for (const auto& [propName, propValue] : interface)
    {
        if (templateCharReplaceOneProperty(str, propName, propValue, ret))
        {
            return propValue;
        }
    }
    return std::nullopt;
}

static void templateCharReplaceObj(
    nlohmann::json::object_t& objPtr, const DBusInterface& interface,
    const size_t index, const std::optional<std::string>& replaceStr)
{
    for (auto& [key, value] : objPtr)
    {
        templateCharReplace(value, interface, index, replaceStr);
    }
}

static void templateCharReplaceArray(
    nlohmann::json::array_t& arrayPtr, const DBusInterface& interface,
    const size_t index, const std::optional<std::string>& replaceStr)
{
    for (auto& value : arrayPtr)
    {
        templateCharReplace(value, interface, index, replaceStr);
    }
}

std::optional<uint64_t> parseAsNumber(std::string_view strView)
{
    if (strView.empty())
    {
        return std::nullopt;
    }

    int base = 10;
    if (strView.starts_with("0x"))
    {
        strView.remove_prefix(2);
        base = 16;
    }
    else
    {
        // zeroed out FRU fields are not seen as numbers
        if (strView.starts_with("00"))
        {
            return std::nullopt;
        }
    }

    uint64_t temp = 0;
    bool fullMatch = false;
    const std::from_chars_result res =
        fromCharsWrapper(strView, temp, fullMatch, base);
    if (res.ec == std::errc{} && fullMatch)
    {
        return temp;
    }

    return std::nullopt;
}

std::optional<DBusValueVariant> templateCharReplaceStr(
    std::string& str, const DBusInterface& interface, const size_t index,
    const std::optional<std::string>& replaceStr)
{
    std::optional<std::string> ret = std::nullopt;

    if (replaceStr)
    {
        replaceAll(str, *replaceStr, std::to_string(index));
    }

    templateCharReplaceOneProperty(str, "index", index, ret);
    return templateCharReplaceLoop(str, interface, ret);
}

// finds the template character (currently set to $) and replaces the value with
// the field found in a dbus object i.e. $ADDRESS would get populated with the
// ADDRESS field from a object on dbus
std::optional<std::string> templateCharReplace(
    nlohmann::json& value, const DBusInterface& interface, const size_t index,
    const std::optional<std::string>& replaceStr)
{
    std::optional<std::string> ret = std::nullopt;

    nlohmann::json::object_t* objPtr =
        value.get_ptr<nlohmann::json::object_t*>();
    if (objPtr != nullptr)
    {
        templateCharReplaceObj(*objPtr, interface, index, replaceStr);
        return ret;
    }

    nlohmann::json::array_t* arrPtr = value.get_ptr<nlohmann::json::array_t*>();
    if (arrPtr != nullptr)
    {
        templateCharReplaceArray(*arrPtr, interface, index, replaceStr);
        return ret;
    }

    const std::string* strPtr = value.get_ptr<std::string*>();

    if (strPtr == nullptr)
    {
        return ret;
    }

    std::string str = *strPtr;

    auto exactVariant =
        templateCharReplaceStr(str, interface, index, replaceStr);
    if (exactVariant.has_value())
    {
        std::visit([&value](auto&& val) { value = val; }, *exactVariant);
        return ret;
    }

    const std::optional<uint64_t> optNum = parseAsNumber(str);
    if (optNum.has_value())
    {
        value = optNum.value();
    }
    else
    {
        value = str;
    }

    return ret;
}

std::optional<std::string> templateCharReplaceStr(
    std::string& value, const DBusObject& object, size_t index,
    const std::optional<std::string>& replaceStr, bool handleLeftOver)
{
    for (const auto& [_, interface] : object)
    {
        auto ret = templateCharReplaceStr(value, interface, index, replaceStr);
        if (ret)
        {
            if (handleLeftOver)
            {
                handleLeftOverTemplateVars(value);
            }
            return value;
        }
    }
    if (handleLeftOver)
    {
        handleLeftOverTemplateVars(value);
    }
    return std::nullopt;
}

sdbusplus::object_path buildInventorySystemPath(std::string& boardName,
                                                const std::string& boardType)
{
    const sdbusplus::object_path basePath(
        "/xyz/openbmc_project/inventory/system");

    boardName = dbus_util::sanitizeForDBusPathSegment(boardName);

    return basePath / toLowerCopy(boardType) / boardName;
}

std::optional<std::string> resolveConfigType(const std::string& type)
{
    if (!type.empty() && dbus_util::sanitizeForDBusPathSegment(type) == type)
    {
        return type;
    }
    return std::nullopt;
}
} // namespace em_utils
