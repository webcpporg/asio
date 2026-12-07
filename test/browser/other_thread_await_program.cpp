// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// browser::async_await called on the main thread with the executor of an io_context a worker made
// and runs: the promise lives in the main thread's JavaScript realm, which the worker cannot reach,
// and the wait's bridge is the worker's. It completes on the worker with other_thread and an
// undefined value made there, posted, no emscripten::val crossing threads, no promise awaited,
// while the main thread's event loop turns (so that a settlement would reach the worker if the
// wait had been taken). browser::on_context_thread tells the two threads apart.
#include <webcpp/asio/browser/async_await.hpp>
#include <webcpp/asio/browser/error.hpp>
#include <webcpp/asio/executor_work_guard.hpp>
#include <webcpp/asio/io_context.hpp>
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

EM_ASYNC_JS(void, turn, (), {
    await new Promise(function(resolve) { setTimeout(resolve, 5); });
});
// clang-format on

struct shared {
    std::atomic<webcpp::asio::io_context*> context{nullptr};
    std::atomic<int> calls{0};
    std::atomic<int> done{0};
    std::atomic<int> on_thread_there{-1};
    // Read on the worker, in its handler: the code, and whether the value is undefined.
    std::atomic<int> code{0};
    std::atomic<int> undefined_there{-1};
};

void* run_worker(void* pointer) {
    auto& state = *static_cast<shared*>(pointer);
    webcpp::asio::io_context io;
    auto const work = webcpp::asio::make_work_guard(io);
    state.on_thread_there = webcpp::asio::browser::on_context_thread(io.get_executor()) ? 1 : 0;
    state.context = &io;
    io.run_for(std::chrono::seconds(5));  // lint-run: the worker's own context, until the handler
    state.done = 1;
    return nullptr;
}
}  // namespace

int main() {
    shared state;
    pthread_t thread{};
    BOOST_TEST_EQ(pthread_create(&thread, nullptr, run_worker, &state), 0);
    for (int attempt = 0; attempt < 1000 && state.context.load() == nullptr; ++attempt) {
        turn();
    }
    auto* const there = state.context.load();
    if (!BOOST_TEST(there != nullptr)) {
        return webcpp::test::exit_status(boost::report_errors());
    }
    BOOST_TEST(!webcpp::asio::browser::on_context_thread(there->get_executor()));
    webcpp::asio::browser::async_await(
        there->get_executor(), emscripten::val::take_ownership(resolved_promise()),
        [&state, there](boost::system::error_code ec, const emscripten::val& value) {
            state.code = ec.value();
            state.undefined_there = value.isUndefined() ? 1 : 0;
            ++state.calls;
            there->stop();
        });
    for (int attempt = 0; attempt < 1000 && state.done.load() == 0; ++attempt) {
        turn();
    }
    int joined = EBUSY;
    for (int attempt = 0; attempt < 100 && joined == EBUSY; ++attempt) {
        joined = pthread_tryjoin_np(thread, nullptr);
        if (joined == EBUSY) {
            turn();
        }
    }
    BOOST_TEST_EQ(joined, 0);
    BOOST_TEST_EQ(state.on_thread_there.load(), 1);
    BOOST_TEST_EQ(state.calls.load(), 1);
    BOOST_TEST_EQ(state.code.load(),
                  static_cast<int>(webcpp::asio::browser::error::errors::other_thread));
    BOOST_TEST_EQ(state.undefined_there.load(), 1);
    std::printf("other thread's await refused\n");
    return webcpp::test::exit_status(boost::report_errors());
}
