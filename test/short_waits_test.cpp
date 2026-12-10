// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// The reactor sleeps through a wait shorter than a millisecond, and through the last part of a
// longer one (doc: #asio-timers-resolution): it never asks the SDK's poll for less time than is
// left, so that the page's event loop turns, instead of polling until the time has passed. A
// wait of 0 still asks for 0, and the event loop never turns in it. Nothing fires early.
//
// No case depends on how soon main runs. A run that starts late finds its timer expired and
// rightly never waits, so a case about a wait repeats it, each time 1 ms longer, until one slept;
// what it checks in every run holds however late the run is. With a library that polls instead,
// the first run that is not late fails its check, which ends the case.

#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/steady_timer.hpp>
#include <webcpp/asio/system_timer.hpp>

#include <webcpp/test/exit_status.hpp>
#include <webcpp/test/page_timeout.hpp>

#include <emscripten/em_js.h>
#include <boost/core/lightweight_test.hpp>
#include <boost/system/error_code.hpp>

#include <chrono>
#include <cstdio>

// clang-format off
EM_JS_DEPS(webcpp_test_short_waits, "$doPollAsync,$UTF8ToString,emscripten_get_now");
// From now on, counts the polls of this thread: those with a timeout of 0 (zero), those with
// another (slept), and those that asked for less than was left until `until` (too_short), a time
// of Emscripten's clock; and keeps the longest timeout asked for (longest).
EM_JS(void, test_watch_polls, (), {
    const polls = globalThis.webcppPolls = {};
    const original = doPollAsync;
    doPollAsync = (descriptors, count, timeout) => {
        polls[timeout === 0 ? 'zero' : 'slept']++;
        // The reactor counts whole microseconds, and the clock's numbers are rounded.
        polls.too_short += timeout + 0.002 < polls.until - _emscripten_get_now();
        polls.longest = Math.max(polls.longest, timeout);
        return original(descriptors, count, timeout);
    };
});
EM_JS(void, test_start_polls, (double until), {
    Object.assign(globalThis.webcppPolls, {until, zero: 0, slept: 0, too_short: 0, longest: 0});
});
EM_JS(int, test_polls, (const char* name), {
    return globalThis.webcppPolls[UTF8ToString(name)];
});
// clang-format on

namespace {

using namespace std::chrono_literals;
using clock_type = std::chrono::steady_clock;

/** Counts the polls from now on, against a wait that is to last until `until`. */
void start_polls(clock_type::time_point until) {
    test_start_polls(std::chrono::duration<double, std::milli>(until.time_since_epoch()).count());
}

/** The polls since start_polls. */
struct polls {
    int zero = test_polls("zero");
    int slept = test_polls("slept");
    int too_short = test_polls("too_short");
    int longest = test_polls("longest");
};

/** The polls that a wait may make without sleeping, however late main runs. */
struct allowed {
    int zero;       // with a timeout of 0
    int too_short;  // that ask for less than is left
};

/**
 run and run_until call poll_one before they wait, which polls with 0; a timer found expired
 is one more poll with 0, which is not too short.
*/
constexpr allowed by_run{.zero = 2, .too_short = 1};
/** run_one waits at once. */
constexpr allowed by_run_one{.zero = 1, .too_short = 0};
/** Any number of polls. */
constexpr int any = -1;
/** A deadline less than a microsecond away is polled for with 0 until the clock's next step. */
constexpr allowed by_run_until{.zero = any, .too_short = 1};
/** The same, and it waits at once. */
constexpr allowed by_run_one_until{.zero = any, .too_short = 0};

/**
 Calls wait(until), which waits until then and returns whether it ended as it should, for
 interval, and then for 1 ms more each time, until one slept while the page's event loop turned.
*/
template <class Wait>
void sleeps(std::chrono::microseconds interval, allowed most, Wait wait) {
    for (;; interval += 1ms) {
        const webcpp::test::page_timeout timeout;
        const auto until = clock_type::now() + interval;
        start_polls(until);
        BOOST_TEST(wait(until));
        const polls made;
        const bool too_soon = clock_type::now() < until;
        const bool zero = most.zero == any || made.zero <= most.zero;
        const bool longest =
            made.longest <= std::chrono::ceil<std::chrono::milliseconds>(interval).count();
        if (too_soon || !zero || made.too_short > most.too_short || !longest) {
            BOOST_ERROR("a wait polled instead of sleeping, or ended too soon");
            std::printf(
                "  a wait of %d us, %s: %d polls of 0, %d with a timeout, of %d ms at most, "
                "%d shorter than the time left\n",
                static_cast<int>(interval.count()), too_soon ? "too soon" : "in time", made.zero,
                made.slept, made.longest, made.too_short);
            return;
        }
        if (made.slept > 0 && timeout.ran()) {
            return;
        }
    }
}

/** Waits of 500, 999, 1,000 and 5,500 microseconds, then of whole milliseconds more. */
template <class Wait>
void each_interval_sleeps(allowed most, Wait wait) {
    for (const auto interval : {500us, 999us, 1000us, 5500us}) {
        sleeps(interval, most, wait);
    }
}

void a_timer_sleeps() {
    webcpp::asio::io_context io;
    webcpp::asio::steady_timer timer(io);
    bool fired = false;
    const auto arm = [&](clock_type::time_point until) {
        fired = false;
        timer.expires_at(until);
        timer.async_wait([&fired](boost::system::error_code ec) { fired = !ec; });
        io.restart();
    };
    each_interval_sleeps(by_run, [&](clock_type::time_point until) {
        arm(until);
        io.run();  // lint-run: the test's event loop
        return fired;
    });
    each_interval_sleeps(by_run_one, [&](clock_type::time_point until) {
        arm(until);
        io.run_one();  // lint-run: the test's event loop
        return fired;
    });
}

// The wait is rounded whichever clock's timer it is for, and whichever timer came first.
// JavaScript's clock of the day counts whole milliseconds, so what is left until a system_timer
// expires is not compared with the steady clock's.
void a_timer_of_another_clock_sleeps() {
    webcpp::asio::io_context io;
    webcpp::asio::system_timer timer(io);
    webcpp::asio::steady_timer later(io);
    const auto interval = 500us;
    for (int longer = 0;; ++longer) {
        bool fired = false;
        const webcpp::test::page_timeout timeout;
        later.expires_after(1h);
        later.async_wait([](boost::system::error_code) {});
        start_polls(clock_type::time_point{});
        timer.expires_after(interval + (longer * 1ms));
        timer.async_wait([&](boost::system::error_code ec) {
            fired = !ec;
            later.cancel();
        });
        io.restart();
        io.run_one();  // lint-run: the test's event loop
        BOOST_TEST(fired);
        const polls made;
        io.run();  // lint-run: the cancelled timer's handler
        if (!BOOST_TEST_LE(made.zero, 1) || (made.slept > 0 && timeout.ran())) {
            return;
        }
    }
}

void a_deadline_sleeps() {
    webcpp::asio::io_context io;
    webcpp::asio::steady_timer pending(io, 1h);
    pending.async_wait([](boost::system::error_code) {});
    each_interval_sleeps(by_run_until, [&io](clock_type::time_point until) {
        return io.run_until(until) == 0;  // lint-run: the test's event loop
    });
    each_interval_sleeps(by_run_one_until, [&io](clock_type::time_point until) {
        return io.run_one_until(until) == 0;  // lint-run: the test's event loop
    });
}

// Whatever polls with 0 asks for 0, and no macrotask runs in it: poll and poll_one with a timer
// pending, a run whose deadline has passed, and one whose timer has expired.
void a_wait_of_zero_never_sleeps() {
    webcpp::asio::io_context io;
    webcpp::asio::steady_timer pending(io, 1h);
    pending.async_wait([](boost::system::error_code) {});
    webcpp::asio::steady_timer expired(io);
    const webcpp::test::page_timeout timeout;
    start_polls(clock_type::now());
    for (int time = 0; time != 50; ++time) {
        BOOST_TEST_EQ(io.poll_one(), 0U);
        BOOST_TEST_EQ(io.poll(), 0U);
        BOOST_TEST_EQ(io.run_one_for(0s), 0U);                         // lint-run: for no time
        BOOST_TEST_EQ(io.run_for(0s), 0U);                             // lint-run: for no time
        BOOST_TEST_EQ(io.run_one_until(clock_type::now() - 1ms), 0U);  // lint-run: for no time
        expired.expires_after(-1ms);
        expired.async_wait([](boost::system::error_code ec) { BOOST_TEST(!ec); });
        BOOST_TEST_EQ(io.run_one(), 1U);  // lint-run: the timer has expired
    }
    const polls made;
    BOOST_TEST_GE(made.zero, 100);
    BOOST_TEST_EQ(made.slept, 0);
    BOOST_TEST(!timeout.ran());
}

}  // namespace

int main() {
    test_watch_polls();
    a_timer_sleeps();
    a_timer_of_another_clock_sleeps();
    a_deadline_sleeps();
    a_wait_of_zero_never_sleeps();
    const int status = boost::report_errors();
    if (status == 0) {
        std::puts("short waits complete");  // what the browser's lane waits for
    }
    return webcpp::test::exit_status(status);
}
