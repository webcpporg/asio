// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// Threads that end before they ever wait, after which main takes the memory each thread's block
// held and overwrites it, as the next allocation of a program does: nothing of the runtime reads a
// thread's stack once its block may be freed. In a build with assertions the runtime checks the
// stack's cookie when the entry's activation first returns its promise, under JSPI; a thread ended
// inside that activation before it ever suspended is already freed by then, and the check reads
// the memory main has overwritten (hash's async_heavy aborted thus under load). asio starts every
// thread with one suspension, so that the check runs while the stack is live, whatever ends it:
// - returned: entries that return at once, each joined;
// - exited: entries that call pthread_exit themselves, each joined;
// - cancelled: entries cancelled at a cancellation point, each joined;
// - detached: detached entries that return at once, their blocks freed by the main thread once it
//   runs its event loop.
#include <webcpp/test/exit_status.hpp>

#include <emscripten.h>
#include <pthread.h>
#include <boost/core/lightweight_test.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {

/** The threads of each kind, started one after another. */
constexpr int threads = 400;

/** The detached threads, each waited for by a turn of the event loop. */
constexpr int detached_threads = 40;

/** Takes the memory a freed thread block (its 64 KiB default stack) held, and overwrites it. */
void overwrite_freed_block() {
    constexpr std::size_t block = (64 * 1024) + 512;
    void* const reused = std::malloc(block);
    if (reused != nullptr) {
        std::memset(reused, 0, block);
        std::free(reused);
    }
}

/** Returns its argument at once. */
void* returned_entry(void* argument) {
    return argument;
}

/** Ends its thread with its argument through pthread_exit. */
void* exited_entry(void* argument) {
    pthread_exit(argument);
}

/** Waits at a cancellation point until cancelled. */
void* cancelled_entry(void* /*argument*/) {
    for (;;) {
        pthread_testcancel();
    }
}

/** How many detached threads ran to their end. */
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables): written by the threads
std::atomic<int> detached_done{0};

/** A detached entry: counts itself, then returns. */
void* detached_entry(void* /*argument*/) {
    ++detached_done;
    return nullptr;
}

/** Threads of `entry`, each joined: how many gave back their value (argument or `expected`). */
int joined(void* (*entry)(void*), bool cancel, void const* expected) {
    std::array<int, threads> values{};
    int matched = 0;
    for (int index = 0; index != threads; ++index) {
        pthread_t thread{};
        void* const value = &values.at(static_cast<std::size_t>(index));
        if (!BOOST_TEST_EQ(pthread_create(&thread, nullptr, entry, value), 0)) {
            break;
        }
        if (cancel) {
            BOOST_TEST_EQ(pthread_cancel(thread), 0);
        }
        void* result = nullptr;
        BOOST_TEST_EQ(pthread_join(thread, &result), 0);
        matched += result == (expected != nullptr ? expected : value) ? 1 : 0;
        overwrite_freed_block();
    }
    return matched;
}

// A turn of the main thread's event loop, through JavaScript's timer: an io_context's run for a
// timer that has expired, or is about to, returns without one.
// clang-format off
EM_ASYNC_JS(void, turn_event_loop, (), {
    await new Promise(function(resolve) { setTimeout(resolve, 1); });
});
// clang-format on

/**
 Detached threads, each freed by the main thread's event loop before the next starts. The group
 checks that detached threads still start, end and are freed under asio's start; the race itself
 is the joined groups' (the main thread frees a detached block only when it runs its event loop,
 so no allocation of main's can overtake a detached thread's end here).
*/
void detached() {
    for (int index = 0; index != detached_threads; ++index) {
        pthread_attr_t attributes{};
        pthread_attr_init(&attributes);
        pthread_attr_setdetachstate(&attributes, PTHREAD_CREATE_DETACHED);
        pthread_t thread{};
        BOOST_TEST_EQ(pthread_create(&thread, &attributes, detached_entry, nullptr), 0);
        pthread_attr_destroy(&attributes);
        // Turns of the event loop until the thread ended, and two more, in which its block is
        // freed; each overwrites what was freed.
        int after = 0;
        for (int turn = 0; turn != 5000 && after != 2; ++turn) {
            if (detached_done.load() == index + 1) {
                ++after;
            }
            turn_event_loop();
            overwrite_freed_block();
        }
        if (after != 2) {
            BOOST_ERROR("a detached thread did not end within 5000 turns of the event loop");
            std::printf("  the detached thread of index %d\n", index);
            return;
        }
    }
    BOOST_TEST_EQ(detached_done.load(), detached_threads);
}

}  // namespace

int main() {
    BOOST_TEST_EQ(joined(returned_entry, false, nullptr), threads);
    BOOST_TEST_EQ(joined(exited_entry, false, nullptr), threads);
    BOOST_TEST_EQ(joined(cancelled_entry, true, PTHREAD_CANCELED), threads);
    detached();
    std::printf("thread exit complete\n");
    return webcpp::test::exit_status(boost::report_errors());
}
