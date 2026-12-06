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
// Under Asyncify the stack is alone while nothing sleeps (Asyncify.currData) and no import that
// Emscripten does not make suspending is on it: an export called from JavaScript that such an
// import runs (an EM_ASM, a library function) would unwind through that JavaScript into the export
// below, which Asyncify cannot do. The depth of those imports is kept by wrapping each of them,
// this library's own import excepted, which the run family calls to ask. Asyncify's export stack
// (Asyncify.exportCallStack) cannot tell: the invoke_* imports of JavaScript exception handling,
// which Asyncify unwinds through, push the table's functions on it too.
//
// The library object is named, never `this`: Closure Compiler turns its methods into free
// functions.

addToLibrary({
    $webcppAsioEntryStacks__deps: [
#if ASYNCIFY
        '$Asyncify',
#endif
    ],
    $webcppAsioEntryStacks__postset: 'webcppAsioEntryStacks.install();',
    $webcppAsioEntryStacks: {
        // The running promising activations, innermost last (JSPI).
        running: [],
        // The activations suspended in one of the module's imports (JSPI).
        suspended: 0,
        // The imports Emscripten does not make suspending on the stack (Asyncify).
        plainImports: 0,
        install() {
#if ASYNCIFY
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
            const instrumentWasmImports = Asyncify.instrumentWasmImports;
            Asyncify.instrumentWasmImports = (imports) => {
                for (const [name, original] of Object.entries(imports)) {
                    if (typeof original !== 'function' || suspending(name, original) ||
                        name === 'webcpp_asio_entry_stack_alone') {
                        continue;
                    }
                    const counted = (...parameters) => {
                        state.plainImports += 1;
                        try {
                            return original(...parameters);
                        } finally {
                            state.plainImports -= 1;
                        }
                    };
                    counted.isAsync = original.isAsync;
                    // The dynamic linker reads a function's signature from it.
                    counted.sig = original.sig;
                    imports[name] = counted;
                }
                return instrumentWasmImports(imports);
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

    // 1 where the run family's entry stack is alone, else 0.
    webcpp_asio_entry_stack_alone__deps: [
        '$webcppAsioEntryStacks',
#if ASYNCIFY == 1
        '$Asyncify',
#endif
    ],
    webcpp_asio_entry_stack_alone: () => {
#if ASYNCIFY == 1
        const state = webcppAsioEntryStacks;
        return Asyncify.currData === null && state.plainImports === 0 ? 1 : 0;
#elif ASYNCIFY == 2
        const state = webcppAsioEntryStacks;
        return state.suspended === 0 && state.running.length <= 1 ? 1 : 0;
#else
        return 1;
#endif
    },
});
