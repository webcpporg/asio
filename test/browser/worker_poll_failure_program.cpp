// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// A worker's wait that the main thread's poll rejects returns an error to the worker, which
// waits again, rather than leaving the worker suspended: the SDK's poll is wrapped to reject the
// first wait with a timeout once the worker started, and the worker's timer still fires.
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
    io.run();  // lint-run: the worker's own context, whose first wait is rejected
    result.done.store(1);
    return nullptr;
}

// clang-format off
// From now on, the first wait with a timeout, the worker's (main waits in JavaScript alone),
// is rejected.
EM_JS(void, reject_next_wait, (), {
    const original = doPollAsync;
    Module['webcppRejectedWaits'] = 0;
    doPollAsync = (descriptors, count, timeout) => {
        if (timeout > 0 && Module['webcppRejectedWaits'] === 0) {
            Module['webcppRejectedWaits'] = 1;
            return Promise.reject(new Error('a rejected wait'));
        }
        return original(descriptors, count, timeout);
    };
});

EM_JS(int, rejected_waits, (), {
    return Module['webcppRejectedWaits'];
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
    reject_next_wait();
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
    BOOST_TEST_EQ(rejected_waits(), 1);
    BOOST_TEST_EQ(result.fired, 1);
    std::printf("worker poll failure complete\n");
    return webcpp::test::exit_status(boost::report_errors());
}
