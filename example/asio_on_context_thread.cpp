// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// tag::program[]
// State requirements before the first WebCPP include, or use a compiler define.
#define WEBCPP_ASIO_REQUIRE_THREADS 1
#include <emscripten/em_js.h>
#include <cstdio>
#include <string>
#include <thread>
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

// Called on any thread; main runs the executor's context.
void print_user(const webcpp::asio::io_context::executor_type& executor, int& status) {
    if (!webcpp::asio::browser::on_context_thread(executor)) {
        webcpp::asio::post(executor, [executor, &status] {
            std::puts("called on another thread: posted to main");
            print_user(executor, status);
        });
        return;
    }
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

int main() {
    // Static, to outlive the thread: a page's main thread must not block to join one.
    static webcpp::asio::io_context io;
    int status = 1;
    sign_in();
    // The guard keeps run waiting until the thread has made its call.
    std::thread([&status, work = webcpp::asio::make_work_guard(io)] {
        print_user(work.get_executor(), status);
    }).detach();
    io.run();  // lint-run: main runs the posted call and waits for the Promise
    return webcpp::test::exit_status(status);
}

// end::program[]
