// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// A worker's io_context awaits promises that its own JavaScript settles: one already resolved,
// one a setTimeout(0) macrotask resolves, and crypto.subtle.digest's. Each must complete while
// the worker's run() waits, well before a two-second guard that would end the run instead.
#include <webcpp/asio/browser/async_await.hpp>
#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/steady_timer.hpp>
#include <webcpp/test/exit_status.hpp>

#include <emscripten.h>
#include <emscripten/val.h>
#include <pthread.h>
#include <boost/core/lightweight_test.hpp>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>

namespace {
// clang-format off
EM_JS(emscripten::EM_VAL, resolved_promise, (), {
    return Emval.toHandle(Promise.resolve(5));
});

EM_JS(emscripten::EM_VAL, timeout_promise, (), {
    return Emval.toHandle(new Promise(resolve => setTimeout(() => resolve(6), 0)));
});

EM_JS(emscripten::EM_VAL, digest_promise, (), {
    return Emval.toHandle(crypto.subtle.digest('SHA-256', new Uint8Array([1, 2, 3]))
        .then(digest => new Uint8Array(digest).length));
});
// clang-format on

struct results {
    std::atomic<int> done{0};
    // Which promises completed, one bit each, with the value each settles to.
    std::atomic<int> completed{0};
    std::atomic<int> errors{0};
};

void* run_worker(void* pointer) {
    auto& result = *static_cast<results*>(pointer);
    webcpp::asio::io_context io;
    int pending = 3;
    webcpp::asio::steady_timer guard(io, std::chrono::seconds(2));
    guard.async_wait([&](boost::system::error_code ec) {
        if (!ec) {
            io.stop();
        }
    });
    const auto await = [&](emscripten::EM_VAL promise, int bit, int expected) {
        webcpp::asio::browser::async_await(
            io.get_executor(), emscripten::val::take_ownership(promise),
            [&, bit, expected](boost::system::error_code ec, const emscripten::val& value) {
                if (ec || value.as<int>() != expected) {
                    ++result.errors;
                }
                result.completed.fetch_or(bit);
                if (--pending == 0) {
                    guard.cancel();
                }
            });
    };
    await(resolved_promise(), 1, 5);
    await(timeout_promise(), 2, 6);
    await(digest_promise(), 4, 32);
    io.run();  // lint-run: the worker's own context
    result.done.store(1);
    return nullptr;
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
    int joined = EBUSY;
    for (int attempt = 0; attempt < 100 && joined == EBUSY; ++attempt) {
        joined = pthread_tryjoin_np(thread, nullptr);
        if (joined == EBUSY) {
            settle();
        }
    }
    BOOST_TEST_EQ(joined, 0);
    BOOST_TEST_EQ(result.errors.load(), 0);
    // 1: Promise.resolve, 2: setTimeout(0), 4: crypto.subtle.digest.
    BOOST_TEST_EQ(result.completed.load(), 7);
    std::printf("worker promises complete\n");
    return webcpp::test::exit_status(boost::report_errors());
}
