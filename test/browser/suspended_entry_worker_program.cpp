// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// On a worker (doc: #asio-run-callers):
// - under JSPI, a pthread's entry suspended in an import the program lists for suspension itself
//   (-sJSPI_IMPORTS), which Emscripten makes suspending as it makes its own, while a setTimeout of
//   that worker calls an export listed for suspension. The runtime makes a pthread's entry
//   promising itself, so asio keeps no activation of it: only the suspension it counts refuses the
//   export's run, which would otherwise let the entry resume first over the export's frames;
// - under Asyncify, the export called through ccall with {async: true} synchronously from
//   JavaScript that the pthread's entry calls, whose suspension would unwind through that
//   JavaScript into the entry: Asyncify's stack of exports holds the entry, which the runtime
//   calls through a dynCall_* export, below the export's call.
// The refused call asserts (the program's assertion handler counts it) and returns 0 having run
// nothing, and the export's own frame is intact after it.
#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/steady_timer.hpp>
#include <webcpp/test/exit_status.hpp>

#include <emscripten.h>
#include <pthread.h>
#include <boost/core/lightweight_test.hpp>
#include <boost/system/error_code.hpp>

#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdio>

namespace {

/** What the program saw: the assertions, and what the listed export did. */
struct observations {
    std::atomic<std::size_t> failed{0};
    std::atomic<int> done{0};
    std::size_t calls = 0;
    std::size_t result = 0;
    int fired = 0;
    bool frame_intact = true;
};

// The assertion handler and the export are free functions: only a global reaches them.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
observations seen;

/** The byte the export fills its own frame with, checked after its run. */
constexpr unsigned char pattern = 0x5a;

}  // namespace

namespace boost {

void assertion_failed(const char* /*expr*/, const char* /*function*/, const char* /*file*/,
                      long /*line*/) {
    ++seen.failed;
}

void assertion_failed_msg(const char* /*expr*/, const char* /*msg*/, const char* /*function*/,
                          const char* /*file*/, long /*line*/) {
    ++seen.failed;
}

}  // namespace boost

/**
 The export listed for suspension: runs an io_context of its own, whose timer would suspend it for
 30 ms, between two reads of a frame of its own.
*/
extern "C" EMSCRIPTEN_KEEPALIVE void test_listed_run() {
    std::array<unsigned char, 512> frame{};
    frame.fill(pattern);
    webcpp::asio::io_context other;
    webcpp::asio::steady_timer timer(other, std::chrono::milliseconds(30));
    timer.async_wait([](boost::system::error_code const& code) {
        if (!code) {
            ++seen.fired;
        }
    });
    seen.result = other.run();  // lint-run: the call refused while the entry is suspended
    for (auto const byte : frame) {
        seen.frame_intact = seen.frame_intact && byte == pattern;
    }
    ++seen.calls;
}

// The import the program lists for suspension: its promise settles once the listed export, called
// from a setTimeout of the same worker meanwhile, has returned and settled.
// clang-format off
EM_JS(void, test_wait_listed, (), {
    return new Promise(function(resolve) {
        setTimeout(function() {
            Promise.resolve(Module['_test_listed_run']()).then(function() { resolve(); });
        }, 0);
    });
});

// The listed export called through ccall with {async: true}, synchronously (Asyncify).
EM_JS(void, test_call_listed, (), {
    Module['ccall']('test_listed_run', null, [], [], {async: true});
});

EM_ASYNC_JS(void, wait_worker, (const void* done), {
    const deadline = performance.now() + 5000;
    while (!Atomics.load(HEAP32, done >>> 2)) {
        if (performance.now() > deadline)
            throw new Error('the worker did not finish');
        await new Promise(function(resolve) { setTimeout(resolve, 5); });
    }
});
// clang-format on

namespace {

void* worker_entry(void* /*argument*/) {
    if (emscripten_has_asyncify() == 2) {
        test_wait_listed();
    } else {
        test_call_listed();
    }
    seen.done.store(1);
    return nullptr;
}

}  // namespace

int main() {
    pthread_t thread{};
    BOOST_TEST_EQ(pthread_create(&thread, nullptr, worker_entry, nullptr), 0);
    wait_worker(&seen.done);
    BOOST_TEST_EQ(pthread_join(thread, nullptr), 0);
    BOOST_TEST_EQ(seen.calls, 1U);
    BOOST_TEST_EQ(seen.result, 0U);
    BOOST_TEST_EQ(seen.fired, 0);
    BOOST_TEST(seen.frame_intact);
    BOOST_TEST_EQ(seen.failed.load(), 1U);
    std::printf("suspended entry on a worker complete\n");
    return webcpp::test::exit_status(boost::report_errors());
}
