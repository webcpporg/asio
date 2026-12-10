// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// A worker's wait that the main thread's poll rejects returns an error to the worker, which
// waits again, rather than leaving the worker suspended: the SDK's poll is wrapped to reject the
// first wait with a timeout once the worker started, and the worker's timer still fires.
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
    std::atomic<int> rejected{0};
    bool fired = false;
};

void* run_worker(void* pointer) {
    auto& result = *static_cast<results*>(pointer);
    webcpp::asio::io_context io;
    // Until a run whose wait was rejected: that run's timer fires only if it waits again.
    result.fired = webcpp::test::run_timer_until(io, result.rejected);
    result.done.store(1);
    return nullptr;
}

// clang-format off
// From now on, the first wait with a timeout, the worker's (main waits in JavaScript alone),
// is rejected, and sets rejected to 1.
EM_JS(void, reject_next_wait, (std::atomic<int>* rejected), {
    const original = doPollAsync;
    doPollAsync = (descriptors, count, timeout) => {
        if (timeout > 0 && Atomics.compareExchange(HEAP32, rejected >>> 2, 0, 1) === 0) {
            return Promise.reject(new Error('a rejected wait'));
        }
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

int main() {
    results result;
    reject_next_wait(&result.rejected);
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
    BOOST_TEST_EQ(result.rejected.load(), 1);
    BOOST_TEST(result.fired);
    std::printf("worker poll failure complete\n");
    return webcpp::test::exit_status(boost::report_errors());
}
