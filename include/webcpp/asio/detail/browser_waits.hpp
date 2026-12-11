// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

#ifndef WEBCPP_ASIO_DETAIL_BROWSER_WAITS_HPP
#define WEBCPP_ASIO_DETAIL_BROWSER_WAITS_HPP

#include <webcpp/asio/config.hpp>

#include WEBCPP_ASIO_BACKEND_HEADER(steady_timer.hpp)  // lint-world: the reactor's timer queues

namespace webcpp::asio::detail {

/**
 Makes an execution context's reactor, and rounds each of its waits up to whole milliseconds.

 Emscripten's select takes microseconds and waits the whole milliseconds in them (6.0.11,
 emscripten_select in select.c): a wait of 999 us returns at once, and the reactor would poll
 over and over until it has passed, the event loop never turning. So the reactor never asks for
 a part of a millisecond: a timer or a deadline is at most 1 ms late, and never early, since the
 reactor reads the clock before it fires one. A wait of 0 stays 0, and a program's own call of
 select is not changed.

 Tip: it is a timer queue that holds no timer. The reactor asks its queues, from the last added
 to the first, how long to wait, each given the least of the answers so far; the first added has
 the last word. So it is made before any timer of its context, as a member of the context.
*/
class browser_waits {
public:
    /**
     Makes context's reactor and rounds its waits.

     @param context The context, which has had no timer yet and outlives this object.
    */
    explicit browser_waits(::webcpp::asio_backend::execution_context& context)
        : reactor_(::webcpp::asio_backend::use_service<reactor>(context)), queue_(context) {
        reactor_.init_task();
        reactor_.add_timer_queue(queue_);
    }

    /** Not copyable: the reactor holds the address of its queue. */
    browser_waits(const browser_waits&) = delete;
    /** Not copy-assignable: the reactor holds the address of its queue. */
    browser_waits& operator=(const browser_waits&) = delete;
    /** Not movable: the reactor holds the address of its queue. */
    browser_waits(browser_waits&&) = delete;
    /** Not move-assignable: the reactor holds the address of its queue. */
    browser_waits& operator=(browser_waits&&) = delete;

    /** Takes the queue back from the reactor. */
    ~browser_waits() { reactor_.remove_timer_queue(queue_); }

private:
    using reactor = ::webcpp::asio_backend::detail::timer_scheduler;
    using timer = ::webcpp::asio_backend::steady_timer;  // lint-world: names its queue's type
    using allocator = ::webcpp::asio_backend::execution_context::allocator<void>;
    // The type of that timer's own queue, so that a program with timers has one instance of it.
    using timer_queue = ::webcpp::asio_backend::detail::timer_queue<
        ::webcpp::asio_backend::detail::chrono_time_traits<timer::clock_type, timer::traits_type>,
        allocator>;

    /** The timer queue that holds no timer and rounds the wait. */
    class queue : public timer_queue {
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

    reactor& reactor_;
    queue queue_;
};

}  // namespace webcpp::asio::detail

#endif  // WEBCPP_ASIO_DETAIL_BROWSER_WAITS_HPP
