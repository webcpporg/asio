// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// asio's JavaScript library on Emscripten (--js-library) that tells the run family whether the
// entry stack it is called on is alone: webcpp_asio_entry_stack_alone, which io_context's admission
// asks (doc: #asio-run-callers). The module's entry stacks (main, an export listed for suspension,
// a pthread's entry) share one C stack in linear memory, which neither JSPI nor Asyncify switches:
// an export that suspends while main is suspended below it has its frames overwritten once main
// resumes first and unwinds, and an export that suspends above a running main, called
// synchronously from JavaScript that main called, returns its promise to that JavaScript and lets
// main go on over its frames. Asyncify refuses the first in a debug build and corrupts memory in
// a release one; JSPI corrupts memory in both.
//
// Under JSPI it keeps the module's promising activations (main and every export of JSPI_EXPORTS),
// as crypto's src/browser/suspension.js does, through Emscripten's own instrumentation
// (Asyncify.makeAsyncFunction and Asyncify.instrumentWasmImports, Emscripten 6.0.11), wrapped from
// the library's start, before the module instantiates: a promising call pushes its activation and
// pops it when it returns without suspending; a suspending import that returns a promise pops the
// activation that suspends and counts it suspended until the promise settles, before WebAssembly
// resumes; a promising call's promise removes its activation when it settles. The stack is alone
// unless another activation is suspended or runs below the current one. A pthread's entry, which
// the runtime makes promising itself, is not kept: its stack is alone while nothing is suspended.
//
// The imports counted are those Emscripten makes suspending, by its own predicate: those it marks
// asynchronous, and those whose names match ASYNCIFY_IMPORTS_EXCEPT_JS_LIBS (EM_ASYNC_JS's
// __asyncjs__ and the program's own -sJSPI_IMPORTS), the pattern built from the same setting.
//
// Under Asyncify the stack is alone while nothing sleeps (Asyncify.currData) and Asyncify's stack
// of exports (Asyncify.exportCallStack, kept by the wrapper Emscripten puts around each export)
// holds one call of an export from JavaScript: an export called from JavaScript that a running
// export called (an EM_ASM's, a library function's) would unwind through that JavaScript into the
// export below, which Asyncify cannot do. The dynCall_* exports above the outermost call are not
// counted: the invoke_* imports of JavaScript exception handling, which Asyncify unwinds through,
// call them. The outermost call counts whatever it is, since the runtime calls a pthread's entry
// through one. They are known by their names where the exports keep them, and else (a release
// build, which minifies the names) through Emscripten's internal table of them, dynCalls, which
// holds their final functions (wasmExports'), the exports as WebAssembly gave them being kept from
// Asyncify.instrumentWasmExports, wrapped here, for every module it instruments: the program's and
// each side module's (-sMAIN_MODULE), which the dynamic linker instruments after it. A dynCall_*
// export that other JavaScript calls above the outermost call, embind's or a program's, is
// therefore not seen. The imports themselves cannot tell, since an optimized build without
// assertions never passes them to Asyncify.instrumentWasmImports and minifies their names.
//
// The library object is named, never `this`: Closure Compiler turns its methods into free
// functions.

addToLibrary({
    $webcppAsioEntryStacks__deps: [
#if ASYNCIFY
        '$Asyncify',
#endif
#if ASYNCIFY == 1
        // dynCalls, Emscripten's internal table of the dynCall_* exports, which this library
        // relies on: reached through the public $dynCallLegacy, which depends on it, as the
        // Emscripten version the superproject pins (6.0.11) has it.
        '$dynCallLegacy',
#endif
    ],
    $webcppAsioEntryStacks__postset: 'webcppAsioEntryStacks.install();',
    $webcppAsioEntryStacks: {
        // The running promising activations, innermost last (JSPI).
        running: [],
        // The activations suspended in one of the module's imports (JSPI).
        suspended: 0,
        // The exports of every module Asyncify instrumented, the program's and each side
        // module's (-sMAIN_MODULE), as WebAssembly exports them (Asyncify).
        rawExports: [],
        // The dynCall_* exports among them, once known since the last module (Asyncify).
        dynCallExports: null,
        // Whether the run family's admission said once that this Emscripten lacks dynCalls.
        toldUnsupported: false,
        // Emscripten's internal dynCalls table, or undefined where this Emscripten has none.
        dynCallsTable() {
            return typeof dynCalls === 'undefined' ? undefined : dynCalls;
        },
        install() {
#if ASYNCIFY == 2
            const state = webcppAsioEntryStacks;
            // The imports Emscripten makes suspending, by the predicate of its own
            // instrumentWasmImports.
            const importPattern = {{{
                new RegExp(`^(${ASYNCIFY_IMPORTS_EXCEPT_JS_LIBS.map((x) => x.split('.')[1])
                    .join('|').replace(/\*/g, '.*')})$`)
            }}};
            const suspending = (name, original) => original.isAsync || importPattern.test(name);
#endif
#if ASYNCIFY == 1
            const state = webcppAsioEntryStacks;
            const instrumentWasmExports = Asyncify.instrumentWasmExports;
            Asyncify.instrumentWasmExports = (exports) => {
                state.rawExports.push(exports);
                state.dynCallExports = null;
                return instrumentWasmExports(exports);
            };
#elif ASYNCIFY == 2
            const remove = (activation) => {
                const index = state.running.indexOf(activation);
                if (index >= 0) {
                    state.running.splice(index, 1);
                }
            };
            const makeAsyncFunction = Asyncify.makeAsyncFunction;
            Asyncify.makeAsyncFunction = (original) => {
                const call = makeAsyncFunction(original);
                return (...parameters) => {
                    const activation = {};
                    state.running.push(activation);
                    let result;
                    try {
                        result = call(...parameters);
                    } catch (error) {
                        remove(activation);
                        throw error;
                    }
                    if (state.running.at(-1) === activation) {
                        state.running.pop();
                    }
                    return result.finally(() => remove(activation));
                };
            };
            // The imports Emscripten makes suspending, each wrapped in place, before Emscripten
            // wraps it, so that crypto's own bookkeeping still finds it among the module's imports.
            const instrumentWasmImports = Asyncify.instrumentWasmImports;
            Asyncify.instrumentWasmImports = (imports) => {
                for (const [name, original] of Object.entries(imports)) {
                    if (typeof original !== 'function' || !suspending(name, original)) {
                        continue;
                    }
                    const counted = (...parameters) => {
                        const result = original(...parameters);
                        if (!result || typeof result.then !== 'function') {
                            return result;
                        }
                        const activation = state.running.pop();
                        state.suspended += 1;
                        return result.finally(() => {
                            state.suspended -= 1;
                            if (activation) {
                                state.running.push(activation);
                            }
                        });
                    };
                    counted.isAsync = original.isAsync;
                    // The dynamic linker reads a function's signature from it.
                    counted.sig = original.sig;
                    imports[name] = counted;
                }
                return instrumentWasmImports(imports);
            };
#endif
        },
    },

    // 1 where the run family's entry stack is alone, else 0. Its signature, for the dynamic linker:
    // a program linked with -sMAIN_MODULE that takes the import's address (JavaScript exception
    // handling's invoke_* under Asyncify, in a release build) makes a WebAssembly function of it
    // from its sig, and fails to load without one.
    webcpp_asio_entry_stack_alone__sig: 'i',
    webcpp_asio_entry_stack_alone__deps: [
        '$webcppAsioEntryStacks',
#if ASYNCIFY == 1
        '$Asyncify',
        // dynCalls, Emscripten's internal table of the dynCall_* exports, which this library
        // relies on: reached through the public $dynCallLegacy, which depends on it, as the
        // Emscripten version the superproject pins (6.0.11) has it.
        '$dynCallLegacy',
#endif
    ],
    webcpp_asio_entry_stack_alone: () => {
#if ASYNCIFY == 1
        const state = webcppAsioEntryStacks;
        // The run is refused where this Emscripten lacks what the library reads, said once on the
        // console: never a throw into C++, whose import is noexcept (an Emscripten without its
        // internal dynCalls table, or one that changed Asyncify's currData or exportCallStack).
        const refuse = (why) => {
            if (!state.toldUnsupported) {
                state.toldUnsupported = true;
                err(`webcpp::asio: ${why}: the run is refused`);
            }
            return 0;
        };
        try {
            if (Asyncify.currData !== null) {
                return 0;
            }
            // The dynCall_* exports, once the exports are assigned: by their names, or (names
            // minified) as the exports whose final functions dynCalls holds.
            if (state.dynCallExports === null) {
                const dynCalls = state.dynCallsTable();
                if (dynCalls === undefined) {
                    return refuse('this library relies on Emscripten\'s internal dynCalls table, ' +
                        'validated with Emscripten 6.0.11, which this Emscripten does not have');
                }
                const tabled = new Set(Object.values(dynCalls));
                state.dynCallExports = new Set();
                for (const exports of state.rawExports) {
                    for (const [name, original] of Object.entries(exports)) {
                        if (name.startsWith('dynCall_') || tabled.has(wasmExports[name])) {
                            state.dynCallExports.add(original);
                        }
                    }
                }
            }
            // The outermost call counts whatever it is: a pthread's entry is called through one.
            const calls = Asyncify.exportCallStack.filter(
                (exported, index) => index === 0 || !state.dynCallExports.has(exported));
            return calls.length <= 1 ? 1 : 0;
        } catch (error) {
            return refuse('this library reads Asyncify\'s state as Emscripten 6.0.11 keeps it, ' +
                `which this Emscripten does not (${error && error.message || error})`);
        }
#elif ASYNCIFY == 2
        const state = webcppAsioEntryStacks;
        return state.suspended === 0 && state.running.length <= 1 ? 1 : 0;
#else
        return 1;
#endif
    },
});
