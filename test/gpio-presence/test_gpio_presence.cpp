#include "gpio-presence/device_presence.hpp"
#include "gpio-presence/gpio_presence_manager.hpp"

#include <fcntl.h>
#include <unistd.h>

#include <gpiod.hpp>
#include <phosphor-logging/lg2.hpp>
#include <xyz/openbmc_project/Inventory/Source/DevicePresence/client.hpp>

#include <array>
#include <stdexcept>

#include <gtest/gtest.h>

using namespace gpio_presence;

class GpioLookupTest : public ::testing::Test
{
  public:
    enum class Failure
    {
        none,
        lookup,
        missing,
        request,
        eventFd,
        invalidFd,
        watcher,
        success,
    };

    static inline size_t lookupCalls = 0;
    static inline size_t requestCalls = 0;
    static inline size_t releaseCalls = 0;
    static inline size_t valueCalls = 0;
    static inline int eventFd = -1;
    static inline Failure failure = Failure::none;

  protected:
    std::array<int, 2> pipeFds{-1, -1};

    void TearDown() override
    {
        failure = Failure::none;
        for (const int fd : pipeFds)
        {
            if (fd >= 0)
            {
                EXPECT_EQ(close(fd), 0);
            }
        }
    }
};

// GNU ld wraps libgpiod calls to exercise failures without GPIO hardware.
gpiod::line realFindLine(const std::string& name) asm(
    "__real__ZN5gpiod9find_lineERKNSt7__cxx1112basic_string"
    "IcSt11char_traitsIcESaIcEEE");
gpiod::line wrapFindLine(const std::string& name) asm(
    "__wrap__ZN5gpiod9find_lineERKNSt7__cxx1112basic_string"
    "IcSt11char_traitsIcESaIcEEE");

gpiod::line wrapFindLine(const std::string& name)
{
    if (name != "GPIO_LOOKUP_TEST")
    {
        return realFindLine(name);
    }

    ++GpioLookupTest::lookupCalls;
    if (GpioLookupTest::failure == GpioLookupTest::Failure::lookup)
    {
        throw std::runtime_error("injected GPIO lookup failure");
    }
    return {};
}

bool realLineEmpty(const gpiod::line* line) asm("__real__ZNK5gpiod4linentEv");
bool wrapLineEmpty(const gpiod::line* line) asm("__wrap__ZNK5gpiod4linentEv");

bool wrapLineEmpty(const gpiod::line* line)
{
    if (GpioLookupTest::failure >= GpioLookupTest::Failure::request)
    {
        return false;
    }
    return realLineEmpty(line);
}

void realLineRequest(
    const gpiod::line* line, const gpiod::line_request& config,
    int value) asm("__real__ZNK5gpiod4line7requestERKNS_12line_requestEi");
void wrapLineRequest(
    const gpiod::line* line, const gpiod::line_request& config,
    int value) asm("__wrap__ZNK5gpiod4line7requestERKNS_12line_requestEi");

void wrapLineRequest(const gpiod::line* line, const gpiod::line_request& config,
                     int value)
{
    if (GpioLookupTest::failure >= GpioLookupTest::Failure::request)
    {
        ++GpioLookupTest::requestCalls;
        if (GpioLookupTest::failure == GpioLookupTest::Failure::request)
        {
            throw std::runtime_error("injected GPIO request failure");
        }
        return;
    }
    realLineRequest(line, config, value);
}

int realEventFd(const gpiod::line* line) asm(
    "__real__ZNK5gpiod4line12event_get_fdEv");
int wrapEventFd(const gpiod::line* line) asm(
    "__wrap__ZNK5gpiod4line12event_get_fdEv");

int wrapEventFd(const gpiod::line* line)
{
    if (GpioLookupTest::failure == GpioLookupTest::Failure::eventFd)
    {
        throw std::runtime_error("injected GPIO event fd failure");
    }
    if (GpioLookupTest::failure == GpioLookupTest::Failure::invalidFd)
    {
        return -1;
    }
    if (GpioLookupTest::failure == GpioLookupTest::Failure::watcher ||
        GpioLookupTest::failure == GpioLookupTest::Failure::success)
    {
        return GpioLookupTest::eventFd;
    }
    return realEventFd(line);
}

void realLineRelease(const gpiod::line* line) asm(
    "__real__ZNK5gpiod4line7releaseEv");
void wrapLineRelease(const gpiod::line* line) asm(
    "__wrap__ZNK5gpiod4line7releaseEv");

void wrapLineRelease(const gpiod::line* line)
{
    if (GpioLookupTest::failure >= GpioLookupTest::Failure::request)
    {
        ++GpioLookupTest::releaseCalls;
        return;
    }
    realLineRelease(line);
}

int realLineValue(const gpiod::line* line) asm(
    "__real__ZNK5gpiod4line9get_valueEv");
int wrapLineValue(const gpiod::line* line) asm(
    "__wrap__ZNK5gpiod4line9get_valueEv");

int wrapLineValue(const gpiod::line* line)
{
    if (GpioLookupTest::failure == GpioLookupTest::Failure::success)
    {
        ++GpioLookupTest::valueCalls;
        throw std::runtime_error("stop simulated GPIO watcher");
    }
    return realLineValue(line);
}

auto requestStop(sdbusplus::async::context& io) -> sdbusplus::async::task<>;

TEST_F(GpioLookupTest, FailedLookupIsRetriedOnReadd)
{
    sdbusplus::async::context ctx;
    GPIOPresenceManager sensor(ctx);
    lookupCalls = 0;
    failure = Failure::lookup;

    auto addConfig = [&] {
        auto config = std::make_unique<DevicePresence>(
            ctx, std::vector<std::string>{"GPIO_LOOKUP_TEST"},
            std::vector<uint64_t>{0}, "lookup-test", sensor.gpioState,
            std::vector<std::string>{});
        sensor.addConfig(sdbusplus::object_path("lookup-test"),
                         std::move(config));
    };

    addConfig();
    EXPECT_EQ(lookupCalls, 1);
    failure = Failure::missing;
    addConfig();
    EXPECT_EQ(lookupCalls, 2);
    addConfig();
    EXPECT_EQ(lookupCalls, 3);
    EXPECT_FALSE(sensor.getPresence("lookup-test"));
}

TEST_F(GpioLookupTest, SetupFailuresAreRetriedAndReleaseRequestedLines)
{
    sdbusplus::async::context ctx;
    GPIOPresenceManager sensor(ctx);
    lookupCalls = 0;
    requestCalls = 0;
    releaseCalls = 0;

    auto addConfig = [&] {
        auto config = std::make_unique<DevicePresence>(
            ctx, std::vector<std::string>{"GPIO_LOOKUP_TEST"},
            std::vector<uint64_t>{0}, "lookup-test", sensor.gpioState,
            std::vector<std::string>{});
        sensor.addConfig(sdbusplus::object_path("lookup-test"),
                         std::move(config));
    };

    failure = Failure::request;
    addConfig();
    EXPECT_EQ(requestCalls, 1);
    EXPECT_EQ(releaseCalls, 0);

    failure = Failure::eventFd;
    addConfig();
    EXPECT_EQ(requestCalls, 2);
    EXPECT_EQ(releaseCalls, 1);

    failure = Failure::invalidFd;
    addConfig();
    EXPECT_EQ(requestCalls, 3);
    EXPECT_EQ(releaseCalls, 2);
    EXPECT_EQ(lookupCalls, 3);
}

TEST_F(GpioLookupTest, WatcherFailureReleasesLineAndSuccessfulReaddReusesIt)
{
    sdbusplus::async::context ctx;
    GPIOPresenceManager sensor(ctx);
    lookupCalls = 0;
    requestCalls = 0;
    releaseCalls = 0;
    valueCalls = 0;

    ASSERT_EQ(pipe(pipeFds.data()), 0);
    const int closedFd = fcntl(pipeFds[0], F_DUPFD_CLOEXEC, 512);
    ASSERT_GE(closedFd, 0);
    ASSERT_EQ(close(closedFd), 0);

    auto addConfig = [&] {
        auto config = std::make_unique<DevicePresence>(
            ctx, std::vector<std::string>{"GPIO_LOOKUP_TEST"},
            std::vector<uint64_t>{0}, "lookup-test", sensor.gpioState,
            std::vector<std::string>{});
        sensor.addConfig(sdbusplus::object_path("lookup-test"),
                         std::move(config));
    };

    failure = Failure::watcher;
    eventFd = closedFd;
    addConfig();
    EXPECT_EQ(lookupCalls, 1);
    EXPECT_EQ(requestCalls, 1);
    EXPECT_EQ(releaseCalls, 1);

    failure = Failure::success;
    eventFd = pipeFds[0];
    addConfig();
    EXPECT_EQ(lookupCalls, 2);
    EXPECT_EQ(requestCalls, 2);
    EXPECT_EQ(releaseCalls, 1);
    addConfig();
    EXPECT_EQ(lookupCalls, 2);
    EXPECT_EQ(requestCalls, 2);

    ctx.spawn(requestStop(ctx));
    ctx.run();
    EXPECT_EQ(valueCalls, 1);
}

auto requestStop(sdbusplus::async::context& io) -> sdbusplus::async::task<>
{
    io.request_stop();
    co_return;
}

TEST(GpioPresence, ConstructionSucceeds)
{
    sdbusplus::async::context ctx;

    gpio_presence::GPIOPresenceManager s(ctx);

    ctx.spawn(requestStop(ctx));
    ctx.run();
}

TEST(GpioPresence, AcceptConfig1Gpio)
{
    sdbusplus::async::context ctx;

    gpio_presence::GPIOPresenceManager sensor(ctx);

    std::string name = "cable0";
    std::string gpioName = "TEST_GPIO";

    std::vector<std::string> gpioNames = {gpioName};
    std::vector<uint64_t> gpioValues = {0};

    std::vector<std::string> parentInvCompatible = {};

    auto c = std::make_unique<gpio_presence::DevicePresence>(
        ctx, gpioNames, gpioValues, name, sensor.gpioState,
        parentInvCompatible);

    sensor.addConfig(name, std::move(c));

    sensor.updatePresence(gpioName, false);

    EXPECT_EQ(sensor.getPresence(name), true);

    sensor.updatePresence(gpioName, true);

    EXPECT_EQ(sensor.getPresence(name), false);

    ctx.spawn(requestStop(ctx));
    ctx.run();
}

auto testDevicePresentDbus(sdbusplus::async::context& ctx)
    -> sdbusplus::async::task<>
{
    gpio_presence::GPIOPresenceManager sensor(ctx);

    std::string busName = sensor.setupBusName();

    std::string name = "cable0";
    std::string gpioName = "TEST_GPIO";

    std::vector<std::string> gpioNames = {gpioName};
    std::vector<uint64_t> gpioValues = {0};

    std::vector<std::string> parentInvCompatible = {
        "com.ibm.Hardware.Chassis.Model.BlueRidge4U",
        "com.ibm.Hardware.Chassis.Model.BlueRidge",
    };

    auto c = std::make_unique<gpio_presence::DevicePresence>(
        ctx, gpioNames, gpioValues, name, sensor.gpioState,
        parentInvCompatible);

    sdbusplus::object_path objPath = c->getObjPath();

    sensor.addConfig(name, std::move(c));

    sensor.updatePresence(gpioName, false);

    lg2::debug("found obj path {OBJPATH}", "OBJPATH", objPath);

    auto client = sdbusplus::client::xyz::openbmc_project::inventory::source::
                      DevicePresence<>(ctx)
                          .service(busName)
                          .path(objPath.str);

    std::string nameFound = co_await client.name();

    assert(nameFound == "cable0");

    auto compatibleFound = co_await client.compatible();

    EXPECT_EQ(compatibleFound, "com.ibm.Hardware.Chassis.Model.BlueRidge4U");

    ctx.request_stop();

    co_return;
}

TEST(GpioPresence, DevicePresentDbus)
{
    sdbusplus::async::context ctx;
    ctx.spawn(testDevicePresentDbus(ctx));
    ctx.run();
}

auto testDevicePresentThenDisappearDbus(sdbusplus::async::context& ctx)
    -> sdbusplus::async::task<>
{
    gpio_presence::GPIOPresenceManager sensor(ctx);

    std::string busName = sensor.setupBusName();

    std::string name = "cable0";
    std::string gpioName = "TEST_GPIO";

    std::vector<std::string> gpioNames = {gpioName};
    std::vector<uint64_t> gpioValues = {0};

    std::vector<std::string> parentInvCompatible = {};

    auto c = std::make_unique<gpio_presence::DevicePresence>(
        ctx, gpioNames, gpioValues, name, sensor.gpioState,
        parentInvCompatible);

    sdbusplus::object_path objPath = c->getObjPath();

    sensor.addConfig(name, std::move(c));

    sensor.updatePresence(gpioName, false);

    lg2::debug("found obj path {OBJPATH}", "OBJPATH", objPath);

    auto client = sdbusplus::client::xyz::openbmc_project::inventory::source::
                      DevicePresence<>(ctx)
                          .service(busName)
                          .path(objPath.str);

    std::string nameFound = co_await client.name();

    assert(nameFound == "cable0");

    // gpio goes high, cable 0 should disappear
    sensor.updatePresence(gpioName, true);

    try
    {
        co_await client.name();
        assert(false);
    }
    catch (std::exception& _)
    {
        // expected, since cable 0 is gone.
        // have to do something here to shut up clang-tidy
        lg2::info("");
    }

    ctx.request_stop();

    co_return;
}

TEST(GpioPresence, DevicePresentThenDisappearDbus)
{
    sdbusplus::async::context ctx;
    ctx.spawn(testDevicePresentThenDisappearDbus(ctx));
    ctx.run();
}

auto testReAddConfigRestoresPresenceDbus(sdbusplus::async::context& ctx)
    -> sdbusplus::async::task<>
{
    gpio_presence::GPIOPresenceManager sensor(ctx);

    std::string busName = sensor.setupBusName();

    std::string name = "cable0";
    std::string gpioName = "TEST_GPIO";

    std::vector<std::string> gpioNames = {gpioName};
    std::vector<uint64_t> gpioValues = {0};
    std::vector<std::string> parentInvCompatible = {};

    // First add: c1 is stored in presenceMap via addConfig.
    auto c1 = std::make_unique<gpio_presence::DevicePresence>(
        ctx, gpioNames, gpioValues, name, sensor.gpioState,
        parentInvCompatible);

    sensor.addConfig(name, std::move(c1));

    // Simulate GPIO event: creates D-Bus interface for c1.
    sensor.updatePresence(gpioName, false);

    // Re-add: simulate config provider restart. The reactor should create
    // c2 D-Bus interface from the cached GPIO state.
    auto c2 = std::make_unique<gpio_presence::DevicePresence>(
        ctx, gpioNames, gpioValues, name, sensor.gpioState,
        parentInvCompatible);

    sdbusplus::object_path objPath = c2->getObjPath();

    sensor.addConfig(name, std::move(c2));

    auto client = sdbusplus::client::xyz::openbmc_project::inventory::source::
                      DevicePresence<>(ctx)
                          .service(busName)
                          .path(objPath.str);

    std::string nameFound = co_await client.name();
    EXPECT_EQ(nameFound, "cable0");

    ctx.request_stop();
    co_return;
}

TEST(GpioPresence, ReAddConfigRestoresPresenceDbus)
{
    sdbusplus::async::context ctx;
    ctx.spawn(testReAddConfigRestoresPresenceDbus(ctx));
    ctx.run();
}
