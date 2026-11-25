#pragma once

#include <sdbusplus/asio/connection.hpp>
#include <sdbusplus/bus/match.hpp>

#include <functional>

namespace power
{

class PowerStatusMonitor
{
  public:
    // callback is invoked when the host state transitions to Running.
    explicit PowerStatusMonitor(sdbusplus::asio::connection& conn,
                                std::function<void()> callback = {});

    bool isPowerOn() const;

  private:
    void handlePowerMatch(sdbusplus::message_t& message);
    void getInitialPowerStatus(sdbusplus::asio::connection& conn);

    bool powerStatusOn = false;
    bool hostRunning = false;
    std::function<void()> onPowerOn;
    sdbusplus::match powerMatch;
};

} // namespace power
