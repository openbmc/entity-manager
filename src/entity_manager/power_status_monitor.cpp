#include "power_status_monitor.hpp"

#include "utils.hpp"

#include <phosphor-logging/lg2.hpp>
#include <sdbusplus/bus/match.hpp>
#include <xyz/openbmc_project/State/Host/client.hpp>

#include <flat_map>
#include <utility>

namespace power
{

using HostState = sdbusplus::common::xyz::openbmc_project::state::Host;

const static std::string path =
    std::format("{}/{}{}", HostState::namespace_path::value,
                HostState::namespace_path::host, 0);
const static constexpr char* property = "CurrentHostState";

PowerStatusMonitor::PowerStatusMonitor(sdbusplus::asio::connection& conn,
                                       std::function<void()> callback) :
    onPowerOn(std::move(callback)),
    powerMatch(static_cast<sdbusplus::bus_t&>(conn),
               "type='signal',interface='" +
                   std::string(em_utils::properties::interface) + "',path='" +
                   std::string(power::path) + "',arg0='" +
                   std::string(HostState::interface) + "'",
               std::bind_front(&PowerStatusMonitor::handlePowerMatch, this))

{
    getInitialPowerStatus(conn);
}

bool PowerStatusMonitor::isPowerOn() const
{
    return powerStatusOn;
}

void PowerStatusMonitor::handlePowerMatch(sdbusplus::message_t& message)
{
    lg2::debug("power match triggered");

    std::string objectName;
    std::flat_map<std::string, std::variant<std::string>> values;
    message.read(objectName, values);
    auto findState = values.find(power::property);
    if (findState != values.end())
    {
        const auto& state = std::get<std::string>(findState->second);
        powerStatusOn = state.ends_with("Running");

        // Transitional states such as TransitioningToRunning also end with
        // "Running", but the host is not up yet; only notify on the final one.
        const bool wasRunning = hostRunning;
        hostRunning = state == HostState::convertHostStateToString(
                                   HostState::HostState::Running);
        if (!wasRunning && hostRunning && onPowerOn)
        {
            onPowerOn();
        }
    }
}

void PowerStatusMonitor::getInitialPowerStatus(
    sdbusplus::asio::connection& conn)
{
    lg2::debug("querying initial power state");

    conn.async_method_call(
        [this](boost::system::error_code ec,
               const std::variant<std::string>& state) {
            if (ec)
            {
                return;
            }
            const auto& value = std::get<std::string>(state);
            powerStatusOn = value.ends_with("Running");
            hostRunning = value == HostState::convertHostStateToString(
                                       HostState::HostState::Running);
        },
        HostState::interface, power::path, em_utils::properties::interface,
        em_utils::properties::get, HostState::interface, power::property);
}

} // namespace power
