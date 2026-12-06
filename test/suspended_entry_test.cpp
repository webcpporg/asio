// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// A run family call on another io_context, from an export listed for suspension, is refused while
// another of the module's entry stacks is suspended or running below it (doc: #asio-run-callers):
// the module's entry stacks share one C stack in linear memory, which neither JSPI nor Asyncify
// switches, so the export's suspension would let the stack below resume or go on first and
// unwind over the export's frames. The export is called (through ccall with {async: true} under
// Asyncify):
// - from a setTimeout while main waits in a run that wakes every millisecond;
// - synchronously from JavaScript a handler of main's run calls;
// - under JSPI, from a setTimeout while main is suspended in an import the program lists for
//   suspension itself (-sJSPI_IMPORTS), which Emscripten makes suspending as it makes its own.
// Each refused call asserts (the program's assertion handler counts it) and returns 0 having run
// nothing, and the export's own frame is intact after it.

#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/post.hpp>
#include <webcpp/asio/steady_timer.hpp>

#include <webcpp/test/exit_status.hpp>

#include <emscripten/em_asm.h>
#include <emscripten/em_js.h>
#include <emscripten/em_macros.h>
#include <boost/core/lightweight_test.hpp>
#include <boost/system/error_code.hpp>

#include <array>
#include <chrono>
#include <cstddef>

namespace {

/** What the program saw: the assertions, and what each call of the listed export did. */
struct observations {
    std::size_t failed = 0;
    std::size_t calls = 0;
    std::size_t result = 0;
    int fired = 0;
    bool frame_intact = true;
};

// The assertion handler is a free function Boost declares and the program defines, and the
// exports are free functions JavaScript calls: only a global reaches them.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
observations seen;

#ifdef BOOST_DISABLE_ASSERTS
constexpr std::size_t asserted = 0;
#else
constexpr std::size_t asserted = 1;
#endif

/** The byte the export fills its own frame with, checked after its run. */
constexpr unsigned char pattern = 0x5a;

}  // namespace

#ifdef BOOST_ENABLE_ASSERT_HANDLER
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
#endif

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
    seen.result = other.run();  // lint-run: the call refused while main is suspended
    for (auto const byte : frame) {
        seen.frame_intact = seen.frame_intact && byte == pattern;
    }
    ++seen.calls;
}

// An import the program lists for suspension (-sJSPI_IMPORTS under JSPI): its promise settles once
// the listed export, called from a setTimeout meanwhile, has returned and settled.
// clang-format off
EM_JS(void, test_wait_listed, (), {
    return new Promise(function(resolve) {
        setTimeout(function() {
            Promise.resolve(Module['_test_listed_run']()).then(function() { resolve(); });
        }, 0);
    });
});
// clang-format on

namespace {

/** Whether the program suspends through JSPI (Asyncify's runtime has its states). */
bool jspi() {
    // clang-format off
    return EM_ASM_INT({ return typeof Asyncify === 'undefined' || Asyncify.State === undefined; }) != 0;
    // clang-format on
}

/** main's run, woken every millisecond, until the listed export returned once more. */
void run_until_called(webcpp::asio::io_context& io, std::size_t calls) {
    webcpp::asio::steady_timer tick(io);
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);

    struct poller {
        webcpp::asio::steady_timer& tick;
        std::size_t calls;
        std::chrono::steady_clock::time_point deadline;

        void operator()(boost::system::error_code const& /*code*/) const {
            if (seen.calls >= calls || std::chrono::steady_clock::now() >= deadline) {
                return;
            }
            tick.expires_after(std::chrono::milliseconds(1));
            tick.async_wait(*this);
        }
    };

    poller{.tick = tick, .calls = calls, .deadline = deadline}({});
    io.run();  // lint-run: main's event loop, suspended while the event calls the export
}

void the_listed_export_from_an_event_is_refused(bool under_jspi) {
    webcpp::asio::io_context io;
    std::size_t const before = seen.failed;
    // clang-format off
    EM_ASM({
        setTimeout(function() {
            if ($0) {
                Module['_test_listed_run']();
            } else {
                Module['ccall']('test_listed_run', null, [], [], {async: true});
            }
        }, 0);
    }, under_jspi ? 1 : 0);
    // clang-format on
    run_until_called(io, 1);
    BOOST_TEST_EQ(seen.calls, 1U);
    BOOST_TEST_EQ(seen.result, 0U);
    BOOST_TEST_EQ(seen.fired, 0);
    BOOST_TEST(seen.frame_intact);
    BOOST_TEST_EQ(seen.failed - before, asserted);
}

// Called synchronously from JavaScript that a handler of main's run calls, the listed export would,
// under JSPI, return its promise to that JavaScript at its suspension, and the handler would go on
// and unwind over its frames; under Asyncify its unwind would go through that JavaScript into main.
void the_listed_export_called_synchronously_is_refused(bool under_jspi) {
    webcpp::asio::io_context io;
    std::size_t const before = seen.failed;
    webcpp::asio::post(io, [under_jspi] {
        // clang-format off
        EM_ASM({
            if ($0) {
                Module['_test_listed_run']();
            } else {
                Module['ccall']('test_listed_run', null, [], [], {async: true});
            }
        }, under_jspi ? 1 : 0);
        // clang-format on
    });
    io.run();  // lint-run: main's event loop, whose handler calls the export
    BOOST_TEST_EQ(seen.calls, 2U);
    BOOST_TEST_EQ(seen.result, 0U);
    BOOST_TEST_EQ(seen.fired, 0);
    BOOST_TEST(seen.frame_intact);
    BOOST_TEST_EQ(seen.failed - before, asserted);
}

// Under JSPI, main suspended in an import the program lists itself: the listed export, called
// from a setTimeout meanwhile, is refused as while main waits in its run.
void the_listed_export_while_main_waits_in_a_listed_import_is_refused() {
    std::size_t const before = seen.failed;
    test_wait_listed();
    BOOST_TEST_EQ(seen.calls, 3U);
    BOOST_TEST_EQ(seen.result, 0U);
    BOOST_TEST_EQ(seen.fired, 0);
    BOOST_TEST(seen.frame_intact);
    BOOST_TEST_EQ(seen.failed - before, asserted);
}

}  // namespace

int main() {
    bool const under_jspi = jspi();
    the_listed_export_from_an_event_is_refused(under_jspi);
    the_listed_export_called_synchronously_is_refused(under_jspi);
    if (under_jspi) {
        the_listed_export_while_main_waits_in_a_listed_import_is_refused();
    }
    return webcpp::test::exit_status(boost::report_errors());
}
