// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// Threads whose entries return at once, never suspending, each joined by main, which then takes
// the memory the thread's block held and overwrites it, as the next allocation of a program does:
// a thread that links asio ends no later than its entry returns, so that nothing of the runtime
// reads the thread's stack once a joiner may have freed it. In a build with assertions the runtime
// checks the stack's cookie when the entry's activation returns its promise, under JSPI; a thread
// ended inside its activation (pthread_exit) is already joined and freed by then, and the check
// reads the memory main has overwritten (hash's async_heavy aborted thus under load).
#include <webcpp/test/exit_status.hpp>

#include <pthread.h>
#include <boost/core/lightweight_test.hpp>

#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

/** The threads started, one after another. */
constexpr int threads = 400;

/** Returns its argument at once. */
void* entry(void* argument) {
    return argument;
}

}  // namespace

int main() {
    // What each thread returns: the address of its own element.
    std::array<int, threads> values{};
    int returned = 0;
    for (int index = 0; index != threads; ++index) {
        pthread_t thread{};
        void* const value = &values.at(static_cast<std::size_t>(index));
        if (!BOOST_TEST_EQ(pthread_create(&thread, nullptr, entry, value), 0)) {
            break;
        }
        void* result = nullptr;
        BOOST_TEST_EQ(pthread_join(thread, &result), 0);
        returned += result == value ? 1 : 0;
        // The freed thread block (its stack of the default 64 KiB) taken and overwritten.
        constexpr std::size_t block = (64 * 1024) + 512;
        void* const reused = std::malloc(block);
        if (reused != nullptr) {
            std::memset(reused, 0, block);
            std::free(reused);
        }
    }
    BOOST_TEST_EQ(returned, threads);
    std::printf("thread exit complete\n");
    return webcpp::test::exit_status(boost::report_errors());
}
