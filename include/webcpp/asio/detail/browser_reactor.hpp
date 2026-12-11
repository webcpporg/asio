// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

#ifndef WEBCPP_ASIO_DETAIL_BROWSER_REACTOR_HPP
#define WEBCPP_ASIO_DETAIL_BROWSER_REACTOR_HPP

#include <webcpp/asio/config.hpp>

#include WEBCPP_ASIO_BACKEND_HEADER(detail/scheduler.hpp)
#include WEBCPP_ASIO_BACKEND_HEADER(steady_timer.hpp)  // lint-world: the reactor's timer queues

#include <type_traits>

namespace webcpp::asio::detail {

/**
 The reactor of every context on Emscripten: the backend's, whose waits are rounded up to whole
 milliseconds.

 Emscripten's select takes microseconds and waits the whole milliseconds in them (6.0.11,
 emscripten_select in select.c): a wait of 999 us returns at once, and the reactor would poll
 over and over until it has passed, the event loop never turning. So the reactor never asks for
 a part of a millisecond: a timer or a deadline is at most 1 ms late, and never early, since the
 reactor reads the clock before it fires one. A wait of 0 stays 0, and a program's own call of
 select is not changed.

 Tip: it holds a timer queue with no timer. The reactor asks its queues, from the last added to
 the first, how long to wait, each given the least of the answers so far; the first added has the
 last word. So the reactor's constructor adds it, before any other can be.
*/
class browser_reactor final : public ::webcpp::asio_backend::detail::timer_scheduler {
    using base = ::webcpp::asio_backend::detail::timer_scheduler;

public:
    /**
     Makes context's reactor, as the backend's service factory does.

     @param context The context, which owns it.
    */
    explicit browser_reactor(::webcpp::asio_backend::execution_context& context)
        : base(context), queue_(context) {
        add_timer_queue(queue_);
    }

    /** Not copyable: a service. */
    browser_reactor(const browser_reactor&) = delete;
    /** Not copy-assignable: a service. */
    browser_reactor& operator=(const browser_reactor&) = delete;
    /** Not movable: a service. */
    browser_reactor(browser_reactor&&) = delete;
    /** Not move-assignable: a service. */
    browser_reactor& operator=(browser_reactor&&) = delete;

    /** Takes the queue out, which the backend's destructor would read. */
    ~browser_reactor() override { remove_timer_queue(queue_); }

private:
    using timer = ::webcpp::asio_backend::steady_timer;  // lint-world: names its queue's type
    using allocator = ::webcpp::asio_backend::execution_context::allocator<void>;
    // The type of that timer's own queue, so that a program with timers has one instance of it.
    using timer_queue = ::webcpp::asio_backend::detail::timer_queue<
        ::webcpp::asio_backend::detail::chrono_time_traits<timer::clock_type, timer::traits_type>,
        allocator>;

    /** The timer queue that holds no timer and rounds the wait. */
    class queue final : public timer_queue {
    public:
        /** Constructs an empty queue of context, which allocates nothing. */
        explicit queue(::webcpp::asio_backend::execution_context& context)
            : timer_queue(allocator(context), 0) {}

        /** The wait the other queues asked for, in microseconds, rounded up to a millisecond. */
        [[nodiscard]] long wait_duration_usec(long others) const override {
            constexpr long millisecond = 1000;
            const long part = others % millisecond;
            return part == 0 ? others : others + (millisecond - part);
        }
    };

    queue queue_;
};

// The specialization below serves what asks for either name.
static_assert(std::is_same_v<::webcpp::asio_backend::detail::reactor,
                             ::webcpp::asio_backend::detail::timer_scheduler>);

}  // namespace webcpp::asio::detail

namespace webcpp::asio_backend {
WEBCPP_ASIO_BACKEND_INLINE_NAMESPACE_BEGIN

// A service's key is its static id, which browser_reactor inherits: the registry makes one, under
// the backend's own key, and a racing thread's second one is destroyed unused, as of any service.
// One definition in the program, as of the rest of browser/src.hpp, which alone includes this.
template <>
// NOLINTNEXTLINE(misc-definitions-in-headers)
detail::timer_scheduler& use_service<detail::timer_scheduler>(execution_context& context) {
    return use_service<::webcpp::asio::detail::browser_reactor>(context);
}

WEBCPP_ASIO_BACKEND_INLINE_NAMESPACE_END
}  // namespace webcpp::asio_backend

#endif  // WEBCPP_ASIO_DETAIL_BROWSER_REACTOR_HPP
