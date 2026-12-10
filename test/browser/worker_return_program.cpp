// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// A pthread entry whose io_context waits for a timer, which suspends the worker, returns its own
// value to pthread_join, in both variants: a program that links asio keeps a thread's raw return
// value across a suspension (test/browser/probes/pthread_return.cpp is the SDK's own behaviour).
#include "worker_wait.hpp"

#include <webcpp/asio/io_context.hpp>
#include <webcpp/test/exit_status.hpp>

#include <emscripten.h>
#include <pthread.h>
#include <boost/core/lightweight_test.hpp>

#include <atomic>
#include <cerrno>
#include <cstdio>

namespace {
struct results {
    std::atomic<int> done{0};
    std::atomic<int> waited{0};
    bool fired = false;
};

void* run_worker(void* pointer) {
    auto& result = *static_cast<results*>(pointer);
    webcpp::asio::io_context io;
    result.fired = webcpp::test::run_timer_until(io, result.waited);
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
    webcpp::test::see_worker_wait(&result.waited);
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
    BOOST_TEST_EQ(result.waited.load(), 1);
    BOOST_TEST(result.fired);
    BOOST_TEST(value == &result);
    std::printf("worker return complete\n");
    return webcpp::test::exit_status(boost::report_errors());
}
