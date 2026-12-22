// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <memory>
#include <string>

namespace gpio_presence
{

// gpio_line.cpp defines these calls and is not part of gpio_presence_lib: the
// machines that run the unit tests have no GPIO lines, so a test can link
// lines of its own in its place.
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

    auto requestEvents() const -> void;

    // The daemon waits on this descriptor, so it has to become readable when
    // an event is waiting.
    auto eventFd() const -> int;

    // Not a bool: the daemon compares the value with
    // gpiod::line_event::RISING_EDGE to tell a high line, and logs a negative
    // one as a failed read.
    auto getValue() const -> int;

    // The daemon asks after every wakeup of the descriptor, also when no event
    // is left to read, so this must not wait for one.
    auto eventPending() const -> bool;

    auto readEvent() const -> void;

    auto release() const -> void;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};

} // namespace gpio_presence
