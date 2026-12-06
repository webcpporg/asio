// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// A pthread entry whose io_context waits for a timer, which suspends the worker, returns its own
// value to pthread_join, in both variants: a program that links asio keeps a thread's raw return
// value across a suspension (test/browser/probes/pthread_return.cpp is the SDK's own behaviour).
#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/steady_timer.hpp>
#include <webcpp/test/exit_status.hpp>

#include <emscripten.h>
#include <pthread.h>
#include <boost/core/lightweight_test.hpp>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>

namespace {
struct results {
    std::atomic<int> done{0};
    int fired = 0;
};

void* run_worker(void* pointer) {
    auto& result = *static_cast<results*>(pointer);
    webcpp::asio::io_context io;
    webcpp::asio::steady_timer timer(io, std::chrono::milliseconds(20));
    timer.async_wait([&](boost::system::error_code ec) {
        if (!ec) {
            ++result.fired;
        }
    });
    io.run();  // lint-run: the worker's own context, which waits for the timer
    result.done.store(1);
    return pointer;
}

// clang-format off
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

int main() {
    results result;
    pthread_t thread{};
    BOOST_TEST_EQ(pthread_create(&thread, nullptr, run_worker, &result), 0);
    wait_worker(&result.done);
    void* value = nullptr;
    int joined = EBUSY;
    for (int attempt = 0; attempt < 100 && joined == EBUSY; ++attempt) {
        joined = pthread_tryjoin_np(thread, &value);
        if (joined == EBUSY) {
            settle();
        }
    }
    BOOST_TEST_EQ(joined, 0);
    BOOST_TEST_EQ(result.fired, 1);
    BOOST_TEST(value == &result);
    std::printf("worker return complete\n");
    return webcpp::test::exit_status(boost::report_errors());
}
