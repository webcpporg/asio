// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// A worker's wait shorter than a millisecond sleeps, as main's does (test/short_waits_test.cpp):
// the worker suspends and its own event loop turns, instead of its asking the main thread for a
// poll that does not wait, over and over, until the time has passed. A run that starts late
// finds its timer expired and rightly never waits, so the wait is repeated, 1 ms longer each time,
// until one slept: a machine slow to start a run only takes more of them. A slow machine also
// hides the polls of a worker that does not sleep to the end of its wait, so the test reads what
// the worker asks for as well: every timeout it gives select is of whole milliseconds.
#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/steady_timer.hpp>
#include <webcpp/test/exit_status.hpp>

#include <emscripten.h>
#include <pthread.h>
#include <sys/select.h>
#include <boost/core/lightweight_test.hpp>
#include <boost/system/error_code.hpp>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>

namespace {
struct results {
    std::atomic<int> done{0};
    /** The worker's polls with a timeout of 0, and with another. */
    std::atomic<int> zero{0};
    std::atomic<int> slept{0};
};

/** The waits asked of select, by the worker alone, that end in a part of a millisecond. */
int part_waits = 0;  // NOLINT(cppcoreguidelines-avoid-non-const-global-variables)

// clang-format off
// Posts a message to this thread, which its event loop delivers.
EM_JS(void, post_message, (), {
    const channel = new MessageChannel();
    const message = globalThis.webcppMessage = {delivered: false};
    channel.port1.onmessage = () => { message.delivered = true; channel.port1.close(); };
    channel.port2.postMessage(0);
});
EM_JS(int, message_delivered, (), { return globalThis.webcppMessage.delivered ? 1 : 0; });
// clang-format on

void* run_worker(void* pointer) {
    using clock_type = std::chrono::steady_clock;
    auto& result = *static_cast<results*>(pointer);
    webcpp::asio::io_context io;
    webcpp::asio::steady_timer timer(io);
    bool slept = false;
    bool polled_once = true;
    bool whole = true;
    for (std::chrono::microseconds interval(900); whole && polled_once && !slept;
         interval += std::chrono::milliseconds(1)) {
        bool fired = false;
        result.zero = 0;
        result.slept = 0;
        post_message();
        timer.expires_after(interval);
        timer.async_wait([&](boost::system::error_code ec) {
            fired = !ec && clock_type::now() >= timer.expiry();
        });
        io.restart();
        io.run_one();  // lint-run: the worker's own context, which waits for the timer
        BOOST_TEST(fired);
        // The one poll of 0 finds the timer expired.
        whole = BOOST_TEST_EQ(part_waits, 0);
        polled_once = BOOST_TEST_LE(result.zero.load(), 1);
        slept = result.slept.load() > 0 && message_delivered() != 0;
    }
    result.done = 1;
    return nullptr;
}

// clang-format off
// On the main thread, where every poll is the worker's: counts them.
EM_JS(void, watch_polls, (std::atomic<int>* zero, std::atomic<int>* slept), {
    const original = doPollAsync;
    doPollAsync = (descriptors, count, timeout) => {
        Atomics.add(HEAP32, (timeout === 0 ? zero : slept) >>> 2, 1);
        return original(descriptors, count, timeout);
    };
});

EM_ASYNC_JS(void, wait_worker, (const void* done), {
    const deadline = performance.now() + 5000;
    while (!Atomics.load(HEAP32, done >>> 2)) {
        if (performance.now() > deadline)
            throw new Error('worker context did not finish');
        await new Promise(function(resolve) { setTimeout(resolve, 5); });
    }
});

EM_ASYNC_JS(void, settle, (),
            { await new Promise(function(resolve) { setTimeout(resolve, 30); }); });
// clang-format on
}  // namespace

// -Wl,--wrap=select (the Jamfiles): the timeouts as the reactor gives them, which Emscripten's
// select then rounds. The linker requires the __real_ and __wrap_ symbol prefixes.
// NOLINTBEGIN(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp,readability-identifier-naming)
extern "C" {
int __real_select(int count, fd_set* reads, fd_set* writes, fd_set* errors, timeval* timeout);

int __wrap_select(int count, fd_set* reads, fd_set* writes, fd_set* errors, timeval* timeout) {
    if (timeout != nullptr && timeout->tv_usec % 1000 != 0) {
        ++part_waits;
    }
    return __real_select(count, reads, writes, errors, timeout);
}
}
// NOLINTEND(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp,readability-identifier-naming)

int main() {
    results result;
    watch_polls(&result.zero, &result.slept);
    pthread_t thread{};
    BOOST_TEST_EQ(pthread_create(&thread, nullptr, run_worker, &result), 0);
    wait_worker(&result.done);
    int joined = EBUSY;
    for (int attempt = 0; attempt < 100 && joined == EBUSY; ++attempt) {
        joined = pthread_tryjoin_np(thread, nullptr);
        if (joined == EBUSY) {
            settle();
        }
    }
    BOOST_TEST_EQ(joined, 0);
    std::printf("worker short waits complete\n");
    return webcpp::test::exit_status(boost::report_errors());
}
