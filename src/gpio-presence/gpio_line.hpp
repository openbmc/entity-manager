// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <string>

namespace gpio_presence
{

// The GPIO line calls of the daemon. They are defined in gpio_line.cpp, which
// is not part of gpio_presence_lib: the machines that run the unit tests have
// no GPIO lines, so a test can link lines of its own in its place.
class GpioLine
{
  public:
    GpioLine();
    ~GpioLine();

    GpioLine(GpioLine&&) noexcept;
    auto operator=(GpioLine&&) noexcept -> GpioLine&;

    // An unknown name is not an error here: the result holds no line, and
    // requestEvents() throws for it.
    static auto find(const std::string& name) -> GpioLine;

    // Throws when the line cannot be requested, for example because another
    // process holds it.
    auto requestEvents() const -> void;

    // The daemon waits on this descriptor, so it has to become readable when
    // an event is waiting.
    auto eventFd() const -> int;

    // @returns          1 if the line is high, 0 if it is low
    auto getValue() const -> int;

    // @returns          true if an event can be read without blocking
    auto eventPending() const -> bool;

    auto readEvent() const -> void;

    auto release() const -> void;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace gpio_presence
