// SPDX-License-Identifier: Apache-2.0
#include "gpio_line.hpp"

#include <gpiod.hpp>

#include <chrono>
#include <memory>
#include <string>

namespace gpio_presence
{

struct GpioLine::Impl
{
    gpiod::line line;
};

GpioLine::GpioLine() : impl(std::make_unique<Impl>()) {}
GpioLine::~GpioLine() = default;

GpioLine::GpioLine(GpioLine&&) noexcept = default;
auto GpioLine::operator=(GpioLine&&) noexcept -> GpioLine& = default;

auto GpioLine::find(const std::string& name) -> GpioLine
{
    GpioLine found;
    found.impl->line = gpiod::find_line(name);
    return found;
}

auto GpioLine::requestEvents() const -> void
{
    gpiod::line_request lineConfig;
    lineConfig.consumer = "gpio-presence";
    lineConfig.request_type = gpiod::line_request::EVENT_BOTH_EDGES;

    impl->line.request(lineConfig);
}

auto GpioLine::eventFd() const -> int
{
    return impl->line.event_get_fd();
}

auto GpioLine::getValue() const -> int
{
    return impl->line.get_value();
}

auto GpioLine::eventPending() const -> bool
{
    return impl->line.event_wait(std::chrono::milliseconds(0));
}

auto GpioLine::readEvent() const -> void
{
    impl->line.event_read();
}

auto GpioLine::release() const -> void
{
    impl->line.release();
}

} // namespace gpio_presence
