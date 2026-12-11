// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

#ifndef WEBCPP_ASIO_BROWSER_SRC_HPP
#define WEBCPP_ASIO_BROWSER_SRC_HPP

#include <webcpp/asio/config.hpp>

#if !WEBCPP_ASIO_HAS_BROWSER_BRIDGE
#error \
    "webcpp::asio::browser::src requires the Emscripten browser bridge; use native/WASI Asio operations on this target"
#else

/**
 What a program on emscripten compiles once: the JavaScript functions asio calls
 (detail/browser_imports.hpp), the yield of the run family and the bridge's functions among them,
 the export the bridge's functions deliver through, and what makes every context's reactor
 (detail/browser_reactor.hpp).

 Tip: /webcpp/asio//asio links it into every program on emscripten, through
 src/browser_src.cpp, with the JavaScript library src/browser/entry_stacks.js; a program built
 otherwise includes it in exactly one source file and links that library with --js-library.
*/
#include <webcpp/asio/browser/bridge.hpp>
#include <webcpp/asio/detail/browser_imports.hpp>
#include <webcpp/asio/detail/browser_reactor.hpp>

#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>
#include <emscripten/val.h>
#ifdef __EMSCRIPTEN_PTHREADS__
#include <emscripten/proxying.h>
#include <emscripten/threading.h>
#include <pthread.h>

#include <cerrno>
#include <memory>
#include <new>
#endif

#include <cstdint>
#include <exception>

// Emval turns the handles C++ passes into values and back, and _emval_decref frees one;
// stackSave and stackRestore keep WebAssembly's stack pointer; UTF8ToString reads a string; and
// ExitStatus is what exit() throws. EM_JS_DEPS has Emscripten link them.
EM_JS_DEPS(webcpp_asio, "$Emval,_emval_decref,$stackSave,$stackRestore,$UTF8ToString,$ExitStatus");

#ifdef __EMSCRIPTEN_PTHREADS__
// Emscripten 6.0.11 takes poll's synchronous path on the main runtime thread, even in a
// suspending entry stack, and on a worker proxies it to the main thread and blocks the worker
// until it returns: the worker's own event loop then runs no macrotask while its io_context
// waits, so a promise that a setTimeout or crypto.subtle settles on the worker never completes
// (test/browser/worker_promise_program.cpp). Both waits go to the SDK's own descriptor wait
// queues, on the main thread where the descriptors are: the main thread's directly, a worker's
// through a proxied task that the main thread finishes when the wait ends, while the worker
// suspends and its event loop runs.
EM_JS_DEPS(webcpp_asio_threaded_poll, "$doPollAsync");
// clang-format off
EM_ASYNC_JS(int, webcpp_asio_main_poll, (void* descriptors, unsigned count, int timeout), {
    return await doPollAsync(descriptors, count, timeout);
});
// clang-format on

namespace webcpp::asio::detail {

/** A worker's poll, which the main thread waits for: its arguments, result and resumption. */
struct worker_poll {
    /** The descriptors, in the worker's memory, which the main thread shares. */
    void* descriptors = nullptr;
    /** How many descriptors. */
    unsigned count = 0;
    /** How long to wait, in milliseconds; negative for no limit. */
    int timeout = 0;
    /** The ready count, or a negated error, once the wait ends. */
    int result = 0;
    /** The task the main thread finishes when the wait ends. */
    em_proxying_ctx* task = nullptr;
    /** The worker's JavaScript function that resumes its suspended poll. */
    emscripten::EM_VAL resume = nullptr;
};

}  // namespace webcpp::asio::detail

// clang-format off
// On the main thread: waits for the worker's descriptors and finishes its task with the count,
// or with failed if the wait rejects, so that the worker never stays suspended. While it calls
// the SDK's poll, Module.webcppAsioWorkerWait is true: a page's own wrapper of that poll can tell
// a worker's wait from the main thread's (test/browser/worker_page.html).
EM_JS(void, webcpp_asio_wait_for_worker, (void* poll, void* descriptors, unsigned count, int timeout, int failed), {
    const finish = ready => {
        if (!ABORT && !(typeof runtimeExited != 'undefined' && runtimeExited)) {
            _webcpp_asio_worker_waited(poll, ready);
        }
    };
    let wait;
    Module['webcppAsioWorkerWait'] = true;
    try {
        wait = doPollAsync(descriptors, count, timeout);
    } finally {
        Module['webcppAsioWorkerWait'] = false;
    }
    wait.then(finish, () => finish(failed));
});

// On the worker: proxies the wait and suspends until resume is called; 0, at once, if the wait
// could not be proxied.
EM_ASYNC_JS(int, webcpp_asio_worker_poll, (void* poll, emscripten::EM_VAL* resume), {
    return await new Promise(resolve => {
        HEAPU32[resume >>> 2] = Emval.toHandle(() => resolve(1));
        if (!_webcpp_asio_worker_wait(poll)) {
            __emval_decref(HEAPU32[resume >>> 2]);
            resolve(0);
        }
    });
});

// On the worker: resumes its suspended poll, and frees the function's handle.
EM_JS(void, webcpp_asio_worker_resume, (emscripten::EM_VAL resume), {
    const resolve = Emval.toValue(resume);
    __emval_decref(resume);
    resolve();
});
// clang-format on

namespace webcpp::asio::detail {

/** On the main thread: starts the wait of the worker's poll at pointer. */
inline void wait_for_worker(em_proxying_ctx* task, void* pointer) {
    auto& poll = *static_cast<worker_poll*>(pointer);
    poll.task = task;
    webcpp_asio_wait_for_worker(pointer, poll.descriptors, poll.count, poll.timeout, -EIO);
}

/** On the worker, once the main thread finished the wait: resumes the poll. */
inline void worker_waited(void* pointer) {
    webcpp_asio_worker_resume(static_cast<worker_poll*>(pointer)->resume);
}

/** On the worker, if the main thread ended first: resumes the poll, which reports nothing. */
inline void worker_wait_cancelled(void* pointer) {
    auto& poll = *static_cast<worker_poll*>(pointer);
    poll.result = 0;
    webcpp_asio_worker_resume(poll.resume);
}

}  // namespace webcpp::asio::detail

/** Proxies the wait of the worker's poll to the main thread; 0 if it could not. */
// NOLINTNEXTLINE(misc-definitions-in-headers)
extern "C" EMSCRIPTEN_KEEPALIVE int webcpp_asio_worker_wait(void* poll) {
    return emscripten_proxy_callback_with_ctx(
               emscripten_proxy_get_system_queue(), emscripten_main_runtime_thread_id(),
               webcpp::asio::detail::wait_for_worker, webcpp::asio::detail::worker_waited,
               webcpp::asio::detail::worker_wait_cancelled, poll)
               ? 1
               : 0;
}

/** Ends the main thread's wait for the worker's poll with ready. */
// NOLINTNEXTLINE(misc-definitions-in-headers)
extern "C" EMSCRIPTEN_KEEPALIVE void webcpp_asio_worker_waited(void* pointer, int ready) {
    auto& poll = *static_cast<webcpp::asio::detail::worker_poll*>(pointer);
    poll.result = ready;
    emscripten_proxy_finish(poll.task);
}

// The linker reserves this spelling for its wrapped syscall import.
// NOLINTNEXTLINE(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp,readability-identifier-naming)
extern "C" int __real___syscall_poll(void* descriptors, unsigned count, int timeout);

// --wrap=__syscall_poll selects this only in the pthread build. The pinned wasm32
// libc import has three i32 arguments and an i32 result. Nonblocking poll uses a
// different import and remains nonsuspending, including inside browser callbacks.
// One definition is required, exactly as for the bridge export below.
// NOLINTNEXTLINE(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp,readability-identifier-naming,misc-definitions-in-headers)
extern "C" int __wrap___syscall_poll(void* descriptors, unsigned count, int timeout) {
    if (emscripten_is_main_runtime_thread()) {
        return webcpp_asio_main_poll(descriptors, count, timeout);
    }
    if (timeout == 0) {
        return __real___syscall_poll(descriptors, count, timeout);
    }
    webcpp::asio::detail::worker_poll poll{
        .descriptors = descriptors,
        .count = count,
        .timeout = timeout,
    };
    if (webcpp_asio_worker_poll(&poll, &poll.resume) == 0) {
        return __real___syscall_poll(descriptors, count, timeout);
    }
    return poll.result;
}

// clang-format off
// On a thread under JSPI: suspends its activation once, for a microtask, before its entry runs.
EM_ASYNC_JS(void, webcpp_asio_thread_started, (), {
    await Promise.resolve();
});
// clang-format on

namespace webcpp::asio::detail {

/** What a thread starts with: the program's entry and its argument. */
struct thread_start {
    /** The entry the program gave pthread_create. */
    void* (*entry)(void*) = nullptr;
    /** Its argument. */
    void* argument = nullptr;
};

/**
 Runs the program's entry and ends the thread with its value: under Asyncify through
 pthread_exit; under JSPI, after one suspension of the thread's activation, by returning it.

 Tip: a worker whose io_context waits suspends (above), and under Asyncify Emscripten 6.0.11
 loses the value an entry returns after a suspension (test/browser/probes/pthread_return.cpp);
 pthread_exit hands the value over in WebAssembly, as returning it does on every other target.
 JSPI keeps the value. There the runtime checks the thread's stack cookie when the entry's
 promising activation first returns its promise, in a debug build: a thread ended inside the
 activation before it ever suspended (by pthread_exit, the program's own or a cancellation) is
 already joined, and its stack freed, by then, and the check reads memory the joiner may have
 reused. The suspension at the start makes that first return happen while the stack is live; a
 later end rejects the promise, which the runtime awaits without the check
 (test/browser/thread_exit_program.cpp).
*/
inline void* start_thread(void* pointer) {
    std::unique_ptr<thread_start> owned(static_cast<thread_start*>(pointer));
    thread_start const start = *owned;
    owned.reset();  // pthread_exit runs no destructor of this frame.
    if (emscripten_has_asyncify() == 2) {
        webcpp_asio_thread_started();
        return start.entry(start.argument);
    }
    pthread_exit(start.entry(start.argument));
}

}  // namespace webcpp::asio::detail

// The linker reserves this spelling for its wrapped function.
// NOLINTNEXTLINE(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp,readability-identifier-naming)
extern "C" int __real_pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                                     void* (*entry)(void*), void* argument);

// --wrap=pthread_create selects this only in the pthread build: every thread, the standard
// library's included, starts through start_thread, so that its entry's value survives a suspension.
// NOLINTNEXTLINE(bugprone-reserved-identifier,cert-dcl37-c,cert-dcl51-cpp,readability-identifier-naming,misc-definitions-in-headers)
extern "C" int __wrap_pthread_create(pthread_t* thread, const pthread_attr_t* attributes,
                                     void* (*entry)(void*), void* argument) {
    auto* const start =
        new (std::nothrow) webcpp::asio::detail::thread_start{.entry = entry, .argument = argument};
    if (start == nullptr) {
        return EAGAIN;
    }
    int const created =
        __real_pthread_create(thread, attributes, webcpp::asio::detail::start_thread, start);
    if (created != 0) {
        delete start;
    }
    return created;
}
#endif

// clang-format off
EM_ASYNC_JS(void, webcpp_asio_yield, (), {
    await new Promise(resolve => {
        const channel = new MessageChannel();
        channel.port1.onmessage = () => {
            channel.port1.close();
            resolve();
        };
        channel.port2.postMessage(0);
    });
});

EM_JS(void, webcpp_asio_await, (emscripten::EM_VAL promise, emscripten::EM_VAL fulfil), {
    const deliver = Emval.toValue(fulfil);
    Promise.resolve(Emval.toValue(promise)).then(
        value => deliver({ok: true, value}),
        value => deliver({ok: false, value}));
});

EM_JS(emscripten::EM_VAL, webcpp_asio_string, (const char* data, std::size_t size), {
    return Emval.toHandle(UTF8ToString(data, size));
});

EM_JS(void, webcpp_asio_report, (emscripten::EM_VAL error), {
    (globalThis.reportError ?? console.error)(Emval.toValue(error));
});

EM_JS(emscripten::EM_VAL, webcpp_asio_function, (emscripten::EM_VAL token, void* bridge, std::uint64_t key), {
    const state = Emval.toValue(token);
    const address = bridge >>> 0;
    return Emval.toHandle(event => {
        // Once Emscripten marks the runtime aborted, nothing enters WebAssembly, as its own
        // callbacks do nothing then. A raw WebAssembly trap need not set ABORT.
        if (!state.alive || ABORT) {
            return;
        }
        // A JavaScript error passes every C++ catch and leaves WebAssembly without running its
        // frames' epilogues, in every build, and without running their destructors unless the
        // build has WebAssembly exceptions (measured with Emscripten 6.0.11). So what must hold
        // however the call ends is kept here: the stack pointer, put back after an error; the
        // count of deliveries in progress, which delivering() reads; and the event's handle,
        // which C++ only borrows.
        const top = stackSave();
        const handle = Emval.toHandle(event);
        const depth = state.depth;
        state.depth = depth + 1;
        try {
            _webcpp_asio_deliver(address, key, handle);
        } catch (error) {
            stackRestore(top);
            // A trap, which abort() throws too, goes on to the page; the runtime's own control
            // flow, exit()'s ExitStatus and 'unwind', ends the delivery, as Emscripten's own
            // callbacks let it; anything else is reported.
            if (error instanceof WebAssembly.RuntimeError) {
                throw error;
            }
            if (!(error instanceof ExitStatus) && error !== 'unwind') {
                (globalThis.reportError ?? console.error)(error);
            }
        } finally {
            state.depth = depth;
            __emval_decref(handle);
        }
    });
});
// clang-format on

namespace webcpp::asio::detail {

/**
 The event a delivery borrows: a val over a handle that the bridge's JavaScript function owns and
 frees however the delivery ends.

 Tip: a union, so that the val is never destroyed, by the delivery's end or by an unwinding that
 runs destructors (WebAssembly exceptions), and never frees the handle twice. A copy of it is a
 reference of its own.
*/
union borrowed_val {
    /**
     Borrows handle.

     @param handle The event's handle, which outlives the delivery.
    */
    explicit borrowed_val(emscripten::EM_VAL handle)
        : value(emscripten::val::take_ownership(handle)) {}

    /** Not copyable: one borrow of one handle. */
    borrowed_val(const borrowed_val&) = delete;
    /** Not copy-assignable: one borrow of one handle. */
    borrowed_val& operator=(const borrowed_val&) = delete;
    /** Not movable: one borrow of one handle. */
    borrowed_val(borrowed_val&&) = delete;
    /** Not move-assignable: one borrow of one handle. */
    borrowed_val& operator=(borrowed_val&&) = delete;

    /** Leaves value as it is, its handle being the JavaScript function's. */
    // Written out: = default is deleted in a union whose member has a non-trivial destructor.
    // NOLINTNEXTLINE(modernize-use-equals-default)
    ~borrowed_val() {}

    /** The event. */
    emscripten::val value;
};

}  // namespace webcpp::asio::detail

// The export is defined here, in the one translation unit of a program that includes this file,
// never inline: an export is one definition the linker keeps.

/** Delivers event to the bridge's registration key; the bridge's JavaScript functions call it. */
// NOLINTNEXTLINE(misc-definitions-in-headers)
extern "C" EMSCRIPTEN_KEEPALIVE void webcpp_asio_deliver(void* bridge, std::uint64_t key,
                                                         emscripten::EM_VAL event) {
    auto& target = *static_cast<webcpp::asio::browser::bridge*>(bridge);
    const webcpp::asio::detail::borrowed_val borrowed(event);
#ifndef WEBCPP_ASIO_NO_EXCEPTIONS
    // A C++ exception is caught here, where catching it frees it: one that reached the page
    // would keep its object for good (332 bytes an escape, measured in trystero's
    // browser_event_loop_test.cpp).
    try {
        target.deliver(key, borrowed.value);
    } catch (const std::exception& e) {
        const auto message = emscripten::val::u8string(e.what());
        webcpp_asio_report(message.as_handle());
    } catch (...) {
        const emscripten::val message("an exception that is not a std::exception");
        webcpp_asio_report(message.as_handle());
    }
#else
    target.deliver(key, borrowed.value);
#endif
}

#endif  // WEBCPP_ASIO_HAS_BROWSER_BRIDGE
#endif  // WEBCPP_ASIO_BROWSER_SRC_HPP
