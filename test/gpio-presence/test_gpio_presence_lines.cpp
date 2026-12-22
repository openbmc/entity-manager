#include "gpio-presence/device_presence.hpp"
#include "gpio-presence/gpio_line.hpp"
#include "gpio-presence/gpio_presence_manager.hpp"

#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <sdbusplus/async.hpp>

#include <cerrno>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

using gpio_presence::DevicePresence;
using gpio_presence::GPIOPresenceManager;

struct BoardLine
{
    bool busy = false;
    bool high = false;
    int eventFd = -1;
};

static auto boardLines() -> std::map<std::string, BoardLine>&
{
    static std::map<std::string, BoardLine> lines;
    return lines;
}

// Starts a test with its own lines. The descriptors of the test before are
// closed here: the lines below opened them and nothing else closes them.
static auto setBoardLines(std::map<std::string, BoardLine> lines) -> void
{
    for (const auto& [_, line] : boardLines())
    {
        if (line.eventFd >= 0)
        {
            close(line.eventFd);
        }
    }
    boardLines() = std::move(lines);
}

// The lines the daemon gets in this executable, in place of gpio_line.cpp.
// They fail the way libgpiod lines do: a name that is not on the board gives a
// line that throws when it is requested or released, and a line that another
// process holds throws when it is requested.
namespace gpio_presence
{

struct GpioLine::Impl
{
    BoardLine* line = nullptr;
};

GpioLine::GpioLine() : impl(std::make_unique<Impl>()) {}
GpioLine::~GpioLine() = default;

GpioLine::GpioLine(GpioLine&&) noexcept = default;
auto GpioLine::operator=(GpioLine&&) noexcept -> GpioLine& = default;

auto GpioLine::find(const std::string& name) -> GpioLine
{
    GpioLine found;
    auto it = boardLines().find(name);
    if (it != boardLines().end())
    {
        found.impl->line = &it->second;
    }
    return found;
}

auto GpioLine::requestEvents() const -> void
{
    if (impl->line == nullptr)
    {
        throw std::logic_error("object not holding a GPIO line handle");
    }
    if (impl->line->busy)
    {
        throw std::system_error(EBUSY, std::system_category());
    }
    impl->line->eventFd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
}

auto GpioLine::eventFd() const -> int
{
    return impl->line->eventFd;
}

auto GpioLine::getValue() const -> int
{
    return impl->line->high ? 1 : 0;
}

auto GpioLine::eventPending() const -> bool
{
    pollfd waiting{.fd = impl->line->eventFd, .events = POLLIN, .revents = 0};
    return poll(&waiting, 1, 0) == 1;
}

auto GpioLine::readEvent() const -> void
{
    eventfd_t events = 0;
    eventfd_read(impl->line->eventFd, &events);
}

auto GpioLine::release() const -> void
{
    if (impl->line == nullptr)
    {
        throw std::logic_error("object not holding a GPIO line handle");
    }
}

} // namespace gpio_presence

static auto configPath(const std::string& name) -> sdbusplus::object_path
{
    return sdbusplus::object_path(
               "/xyz/openbmc_project/inventory/system/board/Yosemite5_MB") /
           name;
}

static auto addDevice(sdbusplus::async::context& ctx,
                      GPIOPresenceManager& sensor, const std::string& name,
                      const std::string& gpioName) -> void
{
    const std::vector<std::string> gpioNames = {gpioName};
    const std::vector<uint64_t> gpioValues = {0};
    const std::vector<std::string> compatible = {
        "com.meta.Hardware.Yosemite5.Bigbend.Boards.MB"};

    auto config = std::make_unique<DevicePresence>(
        ctx, gpioNames, gpioValues, name, sensor.gpioState, compatible);

    sensor.addConfig(configPath(name), std::move(config));
}

// The task that watches a line only looks at the stop request after the next
// event on that line, so without an event ctx.run() would not return.
static auto stop(sdbusplus::async::context& ctx) -> sdbusplus::async::task<>
{
    ctx.request_stop();
    for (const auto& [_, line] : boardLines())
    {
        if (line.eventFd >= 0)
        {
            eventfd_write(line.eventFd, 1);
        }
    }
    co_return;
}

// A pin can still be held by another process when its configuration arrives.
// Once the pin is free, adding the configuration again must detect the device,
// or it stays undetected until the daemon restarts. The pin is low and active
// low, so the device is present.
TEST(GpioPresenceLines, ReAddConfigRetriesFailedLine)
{
    setBoardLines({{"PRSNT_BOOT_N_FF", {.busy = true}}});
    sdbusplus::async::context ctx;
    GPIOPresenceManager sensor(ctx);

    addDevice(ctx, sensor, "MB_E1S0", "PRSNT_BOOT_N_FF");

    boardLines()["PRSNT_BOOT_N_FF"].busy = false;
    addDevice(ctx, sensor, "MB_E1S0", "PRSNT_BOOT_N_FF");

    ctx.spawn(stop(ctx));
    ctx.run();

    EXPECT_TRUE(sensor.getPresence(configPath("MB_E1S0")));
}

// The daemon removes a configuration from a D-Bus signal handler, where an
// exception ends the process and takes the presence of the other devices with
// it. A pin that does not exist is not set up, so removing its configuration
// must not try to release it.
TEST(GpioPresenceLines, RemoveConfigOfFailedLine)
{
    setBoardLines({});
    sdbusplus::async::context ctx;
    GPIOPresenceManager sensor(ctx);

    addDevice(ctx, sensor, "MB_E1S0", "PRSNT_BOOT_N_FF");

    EXPECT_NO_THROW(sensor.removeConfig(configPath("MB_E1S0")));

    ctx.spawn(stop(ctx));
    ctx.run();
}

// A pin that is no longer watched can change without the daemon seeing it. When
// its configuration comes back and the pin cannot be set up, the device must
// not be announced from the level read before the removal.
TEST(GpioPresenceLines, RemoveConfigForgetsLineLevel)
{
    setBoardLines({{"PRSNT_BOOT_N_FF", {}}});
    sdbusplus::async::context ctx;
    GPIOPresenceManager sensor(ctx);

    addDevice(ctx, sensor, "MB_E1S0", "PRSNT_BOOT_N_FF");
    sensor.updatePresence("PRSNT_BOOT_N_FF", false);
    EXPECT_TRUE(sensor.getPresence(configPath("MB_E1S0")));

    sensor.removeConfig(configPath("MB_E1S0"));

    boardLines()["PRSNT_BOOT_N_FF"].busy = true;
    addDevice(ctx, sensor, "MB_E1S0", "PRSNT_BOOT_N_FF");

    ctx.spawn(stop(ctx));
    ctx.run();

    EXPECT_FALSE(sensor.getPresence(configPath("MB_E1S0")));
}
