// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// The waits of contexts that are not webcpp::asio::io_context are of whole milliseconds too, so
// that they sleep instead of polling (doc: #asio-timers-resolution): a thread_pool's, with a
// timer of the steady clock's, of the system's and of a program's own, and with a reactor that a
// descriptor made; the system_context's; and the deadline of a backend io_context's run_for.
//
// The test reads each timeout that a reactor gives select, where a reactor that does not round
// asks for what is left of the wait, which is almost never whole milliseconds. Nothing
// depends on how soon a thread runs: a late one finds its timer expired and rightly never waits,
// so each case is repeated, its wait 1 ms longer each time, until a reactor asked for one.
#include <webcpp/asio/basic_waitable_timer.hpp>
#include <webcpp/asio/execution.hpp>
#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/posix/stream_descriptor.hpp>
#include <webcpp/asio/steady_timer.hpp>
#include <webcpp/asio/system_context.hpp>
#include <webcpp/asio/system_executor.hpp>
#include <webcpp/asio/system_timer.hpp>
#include <webcpp/asio/thread_pool.hpp>
#include <webcpp/test/exit_status.hpp>

#include <emscripten.h>
#include <pthread.h>
#include <sys/select.h>
#include <unistd.h>
#include <boost/core/lightweight_test.hpp>
#include <boost/system/error_code.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>

namespace {
namespace asio = webcpp::asio;

/**
 The timeouts the threads gave select: those that end in a part of a millisecond, and those of a
 wait under test, neither 0 nor the reactor's own five minutes.
*/
// NOLINTBEGIN(cppcoreguidelines-avoid-non-const-global-variables)
std::atomic<int> part_waits{0};
std::atomic<int> waits{0};
// NOLINTEND(cppcoreguidelines-avoid-non-const-global-variables)

/** A clock of the program's own, of which the library knows nothing. */
struct program_clock {
    using duration = std::chrono::steady_clock::duration;
    using rep = duration::rep;
    using period = duration::period;
    using time_point = std::chrono::time_point<program_clock>;
    [[maybe_unused]] static constexpr bool is_steady = true;
    static time_point now() {
        return time_point(std::chrono::steady_clock::now().time_since_epoch());
    }
};

/** Whether a wait of timer's for interval ended, after joining its pool, and not early. */
template <class Timer>
bool waited_on(asio::thread_pool& pool, std::chrono::microseconds interval) {
    bool fired = false;
    Timer timer(pool, interval);
    timer.async_wait([&](boost::system::error_code ec) {
        fired = !ec && Timer::clock_type::now() >= timer.expiry();
    });
    pool.join();
    return fired;
}

template <class Timer>
bool pool_waits(std::chrono::microseconds interval) {
    asio::thread_pool pool(1);
    return waited_on<Timer>(pool, interval);
}

/** The pool's reactor is made by a descriptor, before its first timer. */
bool descriptor_pool_waits(std::chrono::microseconds interval) {
    std::array<int, 2> ends{};
    if (!BOOST_TEST_EQ(::pipe(ends.data()), 0)) {
        return false;
    }
    bool fired = false;
    {
        asio::thread_pool pool(1);
        asio::posix::stream_descriptor const reader(pool, ends[0]);
        fired = waited_on<asio::steady_timer>(pool, interval);
    }
    ::close(ends[1]);
    return fired;
}

/** What became of the system_context's timer: 0 while it waits, then 1 if it fired in time. */
std::atomic<int> system_timer_end{0};  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

bool system_context_waits(std::chrono::microseconds interval) {
    system_timer_end = 0;
    asio::basic_waitable_timer<std::chrono::steady_clock> timer(asio::system_executor{}, interval);
    timer.async_wait([&](boost::system::error_code ec) {
        const bool fired = !ec && std::chrono::steady_clock::now() >= timer.expiry();
        system_timer_end = fired ? 1 : 2;
        system_timer_end.notify_one();
    });
    system_timer_end.wait(0);
    return system_timer_end == 1;
}

/** Nothing but the deadline of run_for ends the wait: the one timer is an hour away. */
bool run_for_waits(std::chrono::microseconds interval) {
    webcpp::asio_backend::io_context io;
    asio::steady_timer timer(io, std::chrono::hours(1));
    timer.async_wait([](boost::system::error_code) {});
    const auto start = std::chrono::steady_clock::now();
    io.run_for(interval);  // lint-run: the worker's own context
    return std::chrono::steady_clock::now() - start >= interval;
}

/** Repeats the wait of a case until a reactor asked select for one. */
void check(const char* name, bool (*wait)(std::chrono::microseconds)) {
    for (std::chrono::microseconds interval(900);; interval += std::chrono::milliseconds(1)) {
        part_waits = 0;
        waits = 0;
        const bool ended = BOOST_TEST(wait(interval));
        const bool whole = BOOST_TEST_EQ(part_waits.load(), 0);
        if (!ended || !whole) {
            std::fprintf(stderr, "a wait of a %s\n", name);
            return;
        }
        if (waits.load() > 0) {
            return;
        }
    }
}

// On a worker, where a join that waits for a pool's thread leaves the main thread's event loop,
// which that thread's wait needs, running.
void* run_cases(void* done) {
    check("thread_pool", pool_waits<asio::steady_timer>);
    check("thread_pool, of the system's clock", pool_waits<asio::system_timer>);
    check("thread_pool, of a program's clock", pool_waits<asio::basic_waitable_timer<program_clock>>);
    check("thread_pool whose reactor a descriptor made", descriptor_pool_waits);
    check("system_context", system_context_waits);
    asio::query(asio::system_executor{}, asio::execution::context).join();
    check("backend io_context's run_for", run_for_waits);
    *static_cast<std::atomic<int>*>(done) = 1;
    return nullptr;
}

// clang-format off
EM_ASYNC_JS(void, wait_cases, (const void* done), {
    const deadline = performance.now() + 15000;
    while (!Atomics.load(HEAP32, done >>> 2)) {
        if (performance.now() > deadline)
            throw new Error('the contexts did not all wait');
        await new Promise(function(resolve) { setTimeout(resolve, 5); });
    }
});
// clang-format on
}  // namespace

// The flags of the Jamfiles: --wrap=select, for the timeouts as the reactor gives them, which
// Emscripten's select then rounds; and --wrap=emscripten_num_logical_cores, for a system_context
// of two threads on every machine. The linker requires the __real_ and __wrap_ symbol prefixes.
// NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp,readability-identifier-naming)
extern "C" {
int __real_select(int count, fd_set* reads, fd_set* writes, fd_set* errors, timeval* timeout);

int __wrap_select(int count, fd_set* reads, fd_set* writes, fd_set* errors, timeval* timeout) {
    if (timeout != nullptr) {
        if (timeout->tv_usec % 1000 != 0) {
            ++part_waits;
        }
        if (timeout->tv_sec < 60 && (timeout->tv_sec != 0 || timeout->tv_usec != 0)) {
            ++waits;
        }
    }
    return __real_select(count, reads, writes, errors, timeout);
}

int __wrap_emscripten_num_logical_cores() { return 1; }
}
// NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp,readability-identifier-naming)

int main() {
    std::atomic<int> done{0};
    // Detached from its start: joined by the main thread, it would need an event loop's turns.
    pthread_attr_t detached{};
    pthread_attr_init(&detached);
    pthread_attr_setdetachstate(&detached, PTHREAD_CREATE_DETACHED);
    pthread_t thread{};
    BOOST_TEST_EQ(pthread_create(&thread, &detached, run_cases, &done), 0);
    pthread_attr_destroy(&detached);
    wait_cases(&done);
    std::printf("worker context waits complete\n");
    return webcpp::test::exit_status(boost::report_errors());
}
