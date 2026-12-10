// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// How a test makes sure that a worker's io_context waits. A worker that arms a timer and runs
// may lose the processor in between for longer than the timer takes, on a busy machine: the run
// then finds the timer expired, fires it and returns without having waited, and no length of the
// timer rules that out. So the worker arms the timer again, until the main thread has seen the
// wait the test is about. The main thread's own bound ends a test whose worker never waits.

#ifndef WEBCPP_TEST_ASIO_WORKER_WAIT_HPP
#define WEBCPP_TEST_ASIO_WORKER_WAIT_HPP

#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/steady_timer.hpp>

#include <emscripten.h>
#include <boost/system/error_code.hpp>

#include <atomic>
#include <chrono>

namespace webcpp::test {

// clang-format off
// On the main thread, before the worker starts: sets seen to 1 once asio's worker adapter hands
// the SDK's poll a wait with a timeout, the one that suspends the worker.
EM_JS(void, see_worker_wait, (std::atomic<int>* seen), {
    const original = doPollAsync;
    doPollAsync = (descriptors, count, timeout) => {
        if (Module['webcppAsioWorkerWait'] && timeout > 0) {
            Atomics.store(HEAP32, seen >>> 2, 1);
        }
        return original(descriptors, count, timeout);
    };
});
// clang-format on

/**
 On the worker: runs io, which has no other work, for a timer, again until the main thread has set
 seen; whether the last run's timer fired. Leaves io stopped.
*/
inline bool run_timer_until(webcpp::asio::io_context& io, const std::atomic<int>& seen) {
    webcpp::asio::steady_timer timer(io);
    bool fired = false;
    do {
        fired = false;
        timer.expires_after(std::chrono::milliseconds(20));
        timer.async_wait([&fired](boost::system::error_code ec) { fired = !ec; });
        io.restart();
        io.run();  // lint-run: the worker's own context, which waits for the timer
    } while (seen.load() == 0);
    return fired;
}

}  // namespace webcpp::test

#endif  // WEBCPP_TEST_ASIO_WORKER_WAIT_HPP
