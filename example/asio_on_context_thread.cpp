// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// tag::program[]
// State requirements before the first WebCPP include, or use a compiler define.
#define WEBCPP_ASIO_REQUIRE_THREADS 1
#include <emscripten/em_js.h>
#include <pthread.h>
#include <cstdio>
#include <string>
#include <webcpp/asio/browser/async_await.hpp>
#include <webcpp/asio/executor_work_guard.hpp>
#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/post.hpp>
#include <webcpp/test/exit_status.hpp>

// clang-format off
// A Promise of the page's JavaScript. Another thread is a worker, whose JavaScript has no `user`.
EM_JS(void, sign_in, (), {
    globalThis.user = new Promise(resolve => setTimeout(() => resolve('Ada'), 20));
});
// clang-format on

namespace {
// Called on the context's thread, whose JavaScript has `user`.
void await_user(const webcpp::asio::io_context::executor_type& executor, int& status) {
    webcpp::asio::browser::async_await(
        executor, emscripten::val::global("user"),
        [&status](boost::system::error_code ec, const emscripten::val& user) {
            if (ec) {
                return;
            }
            std::printf("user: %s\n", user.as<std::string>().c_str());
            status = 0;
        });
}

// Called on any thread.
void print_user(const webcpp::asio::io_context::executor_type& executor, int& status) {
    if (webcpp::asio::browser::on_context_thread(executor)) {
        await_user(executor, status);
        return;
    }
    webcpp::asio::post(executor, [executor, &status] {
        std::puts("called on another thread: posted to main");
        await_user(executor, status);
    });
}
}  // namespace

int main() {
    // Static, to outlive the thread: a page's main thread must not block to join one.
    static webcpp::asio::io_context io;
    static int status = 1;
    // The guard keeps run waiting until the thread has made its call.
    static auto work = webcpp::asio::make_work_guard(io);
    sign_in();
    // Detached from the start: std::thread's detach, called after the thread has ended, joins it.
    pthread_attr_t detached{};
    pthread_attr_init(&detached);
    pthread_attr_setdetachstate(&detached, PTHREAD_CREATE_DETACHED);
    pthread_t thread{};
    const int error = pthread_create(
        &thread, &detached,
        [](void*) -> void* {
            print_user(work.get_executor(), status);
            work.reset();
            return nullptr;
        },
        nullptr);
    pthread_attr_destroy(&detached);
    if (error != 0) {
        return webcpp::test::exit_status(1);
    }
    io.run();  // lint-run: main runs the posted call and waits for the Promise
    return webcpp::test::exit_status(status);
}

// end::program[]
