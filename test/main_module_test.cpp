// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// A program that links dynamically (-sMAIN_MODULE=2, every object position-independent) under
// Asyncify with exceptions, in release: it loads and its run completes a posted handler and a
// timer, a load-and-run test of that configuration. It also guards entry_stacks.js's signature
// for webcpp_asio_entry_stack_alone, but only together with the import's noexcept: the dynamic
// linker makes a WebAssembly function of a JavaScript import whose address the program takes,
// from its signature, and such a program failed to load without one ("Cannot read properties of
// undefined (reading 'slice')" in convertJsFunctionToWasm, Task 13 of crypto's browser backend);
// with the import noexcept, no build tested takes its address, so the test fails only if the
// import loses both its noexcept and its __sig.

#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/post.hpp>
#include <webcpp/asio/steady_timer.hpp>

#include <webcpp/test/exit_status.hpp>

#include <boost/core/lightweight_test.hpp>
#include <boost/system/error_code.hpp>

#include <chrono>
#include <cstddef>
#include <cstdio>
#include <stdexcept>
#include <string>

int main() {
    webcpp::asio::io_context context;
    std::string seen;
    webcpp::asio::post(context, [&seen] {
        // A handler that throws and catches, so that the run goes through exception handling.
        try {
            throw std::runtime_error("posted");
        } catch (std::runtime_error const& caught) {
            seen += caught.what();
        }
    });
    webcpp::asio::steady_timer timer(context, std::chrono::milliseconds(1));
    timer.async_wait(
        [&seen](boost::system::error_code const& code) { seen += code ? " failed" : " waited"; });
    std::size_t const ran = context.run();  // lint-run: the run of the configuration tested
    BOOST_TEST_EQ(ran, 2U);
    BOOST_TEST_EQ(seen, "posted waited");
    std::printf("main module: %s\n", seen.c_str());
    return webcpp::test::exit_status(boost::report_errors());
}
