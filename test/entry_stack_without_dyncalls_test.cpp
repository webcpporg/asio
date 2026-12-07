// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// Under Asyncify, an Emscripten without its internal dynCalls table, which entry_stacks.js relies
// on, or that renamed Asyncify's stack of exports: the run family's admission refuses the run,
// says why once on the console, and lets no JavaScript exception into the C++ frames of a
// noexcept import. With both given back, the run runs. Built with assertions off, so that the
// refusal is the run's value.

#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/post.hpp>

#include <webcpp/test/exit_status.hpp>

#include <boost/core/lightweight_test.hpp>

#include <emscripten/em_js.h>

#include <cstddef>

namespace {

// Hides Emscripten's dynCalls table from entry_stacks.js (hidden 1), as an Emscripten without it
// would, or gives it back (hidden 0); the cache of the dynCall_* exports is reset either way.
// clang-format off
EM_JS(void, test_hide_dyncalls, (int hidden), {
    const state = webcppAsioEntryStacks;
    if (hidden) {
        state.keptDynCallsTable = state.dynCallsTable;
        state.dynCallsTable = () => undefined;
    } else {
        state.dynCallsTable = state.keptDynCallsTable;
    }
    state.dynCallExports = null;
});
// clang-format on

// Makes Asyncify's stack of exports throw when read as entry_stacks.js reads it (hidden 1), as an
// Emscripten that changed it would, Emscripten's own pushes and pops going on, or gives it back
// (hidden 0).
// clang-format off
EM_JS(void, test_hide_export_call_stack, (int hidden), {
    if (hidden) {
        const kept = Asyncify.exportCallStack;
        globalThis.keptExportCallStack = kept;
        Asyncify.exportCallStack = new Proxy(kept, {
            get(target, name) {
                if (name === 'filter') {
                    throw new TypeError('exportCallStack.filter is not a function');
                }
                const value = Reflect.get(target, name);
                return typeof value === 'function' ? value.bind(target) : value;
            },
        });
    } else {
        Asyncify.exportCallStack = globalThis.keptExportCallStack;
    }
});
// clang-format on

}  // namespace

int main() {
    webcpp::asio::io_context context;
    int ran = 0;
    webcpp::asio::post(context, [&ran] { ++ran; });
    test_hide_dyncalls(1);
    std::size_t const refused = context.run();  // lint-run: the admission tested
    test_hide_dyncalls(0);
    BOOST_TEST_EQ(refused, 0U);
    BOOST_TEST_EQ(ran, 0);
    // Without Asyncify's stack of exports, renamed by another Emscripten: refused too, the
    // TypeError caught in the import.
    context.restart();
    test_hide_export_call_stack(1);
    std::size_t const unread = context.run();  // lint-run: the admission tested
    test_hide_export_call_stack(0);
    BOOST_TEST_EQ(unread, 0U);
    BOOST_TEST_EQ(ran, 0);
    context.restart();
    std::size_t const admitted = context.run();  // lint-run: the admission tested
    BOOST_TEST_EQ(admitted, 1U);
    BOOST_TEST_EQ(ran, 1);
    return webcpp::test::exit_status(boost::report_errors());
}
