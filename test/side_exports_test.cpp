// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// Under Asyncify, the exports of another module that Emscripten instruments after the program's
// own, as its dynamic linker does for every side module (-sMAIN_MODULE, libdylink.js), leave the
// run family's refusal reading the program's own dynCall_* exports (doc: #asio-run-callers): a
// WebAssembly module of one export, dynCall_ii, is instantiated and its exports passed through
// Asyncify.instrumentWasmExports before main's run, which then runs inside a try block, where the
// program's JavaScript exception handling calls its own dynCall_* exports through the invoke_*
// imports. The run runs its handler and its timer; nothing asserts.
#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/post.hpp>
#include <webcpp/asio/steady_timer.hpp>
#include <webcpp/test/exit_status.hpp>

#include <emscripten/em_asm.h>
#include <boost/core/lightweight_test.hpp>
#include <boost/system/error_code.hpp>

#include <chrono>
#include <cstddef>
#include <stdexcept>

namespace {

// The assertions of the run family, counted by the handler below.
// NOLINTNEXTLINE(cppcoreguidelines-avoid-non-const-global-variables)
std::size_t assertions = 0;

/** Passes another module's exports through Asyncify's instrumentation, as a side module's. */
void instrument_another_module() {
    // clang-format off
    EM_ASM({
        const bytes = new Uint8Array([
            0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00,
            0x01, 0x07, 0x01, 0x60, 0x02, 0x7f, 0x7f, 0x01, 0x7f,
            0x03, 0x02, 0x01, 0x00,
            0x07, 0x0e, 0x01, 0x0a, 0x64, 0x79, 0x6e, 0x43, 0x61, 0x6c, 0x6c, 0x5f, 0x69, 0x69,
            0x00, 0x00,
            0x0a, 0x06, 0x01, 0x04, 0x00, 0x41, 0x00, 0x0b]);
        const instance = new WebAssembly.Instance(new WebAssembly.Module(bytes), {});
        Asyncify.instrumentWasmExports(instance.exports);
    });
    // clang-format on
}

/** A run inside a try block, its handler and its timer: how many handlers ran. */
std::size_t run_in_try() {
#ifdef __cpp_exceptions
    try {
        webcpp::asio::io_context io;
        std::size_t ran = 0;
        webcpp::asio::post(io, [&ran] { ++ran; });
        webcpp::asio::steady_timer timer(io, std::chrono::milliseconds(5));
        timer.async_wait([&ran](boost::system::error_code const& code) {
            if (!code) {
                ++ran;
            }
        });
        io.run();  // lint-run: the program's event loop, under a try block
        return ran;
    } catch (std::exception const&) {
        return 0;
    }
#else
    return 0;  // The program is built with exceptions (test/Jamfile); this is never run.
#endif
}

}  // namespace

namespace boost {

void assertion_failed(const char* /*expr*/, const char* /*function*/, const char* /*file*/,
                      long /*line*/) {
    ++assertions;
}

void assertion_failed_msg(const char* /*expr*/, const char* /*msg*/, const char* /*function*/,
                          const char* /*file*/, long /*line*/) {
    ++assertions;
}

}  // namespace boost

int main() {
    instrument_another_module();
    BOOST_TEST_EQ(run_in_try(), 2U);
    BOOST_TEST_EQ(assertions, 0U);
    return webcpp::test::exit_status(boost::report_errors());
}
