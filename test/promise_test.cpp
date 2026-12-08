// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// Promise values, cancellation and lifetime (doc: #asio-promises).
#include <emscripten/em_js.h>
#include <boost/core/lightweight_test.hpp>
#include <webcpp/asio/any_io_executor.hpp>
#include <webcpp/asio/bind_cancellation_slot.hpp>
#include <webcpp/asio/bind_executor.hpp>
#include <webcpp/asio/browser/async_await.hpp>
#include <webcpp/asio/cancellation_signal.hpp>
#include <webcpp/asio/defer.hpp>
#include <webcpp/asio/deferred.hpp>
#include <webcpp/asio/execution/outstanding_work.hpp>
#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/post.hpp>
#include <webcpp/asio/prefer.hpp>
#include <webcpp/asio/steady_timer.hpp>
#include <webcpp/asio/strand.hpp>
#include <webcpp/test/browser_values.hpp>
#include <webcpp/test/exit_status.hpp>
#ifndef WEBCPP_ASIO_NO_EXCEPTIONS
#include <webcpp/asio/co_spawn.hpp>
#include <webcpp/asio/use_awaitable.hpp>
#endif
#include <chrono>
#include <memory>
#include <string_view>
#include <utility>

namespace {
using namespace std::chrono_literals;
using webcpp::asio::browser::async_await;
namespace error = webcpp::asio::browser::error;
using emscripten::val;

// clang-format off
// Counts the calls of Object.prototype.hasOwnProperty that ask for "other_thread" from now
// (counting 1) or restores it and returns the count (counting 0).
EM_JS(int, count_other_thread_questions, (int counting), {
    if (counting) {
        const original = Object.prototype.hasOwnProperty;
        globalThis.__webcppOtherThreadQuestions = 0;
        globalThis.__webcppHasOwnProperty = original;
        Object.prototype.hasOwnProperty = function(key) {
            if (key === "other_thread") {
                globalThis.__webcppOtherThreadQuestions += 1;
            }
            return original.call(this, key);
        };
        return 0;
    }
    Object.prototype.hasOwnProperty = globalThis.__webcppHasOwnProperty;
    return globalThis.__webcppOtherThreadQuestions;
});
// clang-format on

/**
 A settlement asks nothing of the refusal of another thread's io_context (fix-wave re-review,
 round 1 Minor 1): the refusal reaches the operation through its own call, so that a settled
 promise costs no question about it, with pthreads or without.
*/
void settlement_asks_nothing_of_a_refusal() {
    webcpp::asio::io_context io;
    int called = 0;
    count_other_thread_questions(1);
    async_await(io.get_executor(), val::take_ownership(test_promise_after(1, 7, false)),
                [&](boost::system::error_code ec, const val& value) {
                    BOOST_TEST(!ec);
                    BOOST_TEST_EQ(value.as<int>(), 7);
                    ++called;
                });
    io.run();  // lint-run: the test's event loop
    BOOST_TEST_EQ(count_other_thread_questions(0), 0);
    BOOST_TEST_EQ(called, 1);
}

void resolved_and_rejected_promises() {
    webcpp::asio::io_context io;
    int called = 0;
    async_await(io.get_executor(), val::take_ownership(test_promise_after(20, 42, false)),
                [&](boost::system::error_code ec, const val& value) {
                    BOOST_TEST(!ec);
                    BOOST_TEST_EQ(value.as<int>(), 42);
                    ++called;
                });
    async_await(io.get_executor(), val::take_ownership(test_promise_after(20, 9, true)),
                [&](boost::system::error_code ec, const val& value) {
                    BOOST_TEST(ec == error::promise_rejected);
                    BOOST_TEST_EQ(std::string_view(ec.category().name()), "webcpp.asio");
                    BOOST_TEST_EQ(ec.value(), 1);
                    BOOST_TEST_EQ(ec.message(), "the promise was rejected");
                    BOOST_TEST_EQ(value.as<int>(), 9);
                    ++called;
                });
    io.run();  // lint-run: the test's event loop
    BOOST_TEST_EQ(called, 2);
    BOOST_TEST_EQ(error::make_error_code(error::other_thread).message(),
                  "the io_context belongs to another thread: await a promise on the thread that "
                  "made the io_context");
    BOOST_TEST_EQ(error::category().message(99), "unknown webcpp.asio error");
}

void completion_tokens_work() {
    webcpp::asio::io_context io;
    int called = 0;
    auto pending = async_await(io.get_executor(), val(7), webcpp::asio::deferred);
    std::move(pending)([&](boost::system::error_code ec, const val& value) {
        BOOST_TEST(!ec);
        BOOST_TEST_EQ(value.as<int>(), 7);
        ++called;
    });
#ifndef WEBCPP_ASIO_NO_EXCEPTIONS
    webcpp::asio::co_spawn(
        io,
        [&]() -> webcpp::asio::awaitable<void> {
            const auto value =
                co_await async_await(io.get_executor(), val(8), webcpp::asio::use_awaitable);
            BOOST_TEST_EQ(value.as<int>(), 8);
        },
        [&](const std::exception_ptr& exception) {
            BOOST_TEST(!exception);
            ++called;
        });
#endif
    io.run();  // lint-run: the test's event loop
#ifdef WEBCPP_ASIO_NO_EXCEPTIONS
    BOOST_TEST_EQ(called, 1);
#else
    BOOST_TEST_EQ(called, 2);
#endif
}

void cancellation_completes_before_settlement(webcpp::asio::cancellation_type kind) {
    webcpp::asio::io_context io;
    webcpp::asio::cancellation_signal signal;
    int called = 0;
    async_await(io.get_executor(), val::take_ownership(test_promise_after(1000, 42, false)),
                webcpp::asio::bind_cancellation_slot(
                    signal.slot(), [&](boost::system::error_code ec, const val& value) {
                        BOOST_TEST(ec == webcpp::asio::error::operation_aborted);
                        BOOST_TEST(value.isUndefined());
                        ++called;
                    }));
    webcpp::asio::steady_timer timer(io, 20ms);
    timer.async_wait([&](boost::system::error_code ec) {
        BOOST_TEST(!ec);
        signal.emit(kind);
        signal.emit(kind);
    });
    const auto before = std::chrono::steady_clock::now();
    io.run();  // lint-run: the test's event loop
    BOOST_TEST(std::chrono::steady_clock::now() - before < 500ms);
    BOOST_TEST_EQ(called, 1);
    BOOST_TEST(!signal.slot().has_handler());
    // Keep the context alive through the late settlement, which must not complete again.
    io.restart();
    timer.expires_after(1100ms);
    timer.async_wait([](boost::system::error_code) {});
    io.run();  // lint-run: observe the discarded late settlement
    BOOST_TEST_EQ(called, 1);
}

void never_settling_promises_keep_work() {
    webcpp::asio::io_context io;
    webcpp::asio::cancellation_signal signal;
    int called = 0;
    async_await(io.get_executor(), val::take_ownership(test_never_settles()),
                webcpp::asio::bind_cancellation_slot(
                    signal.slot(), [&](boost::system::error_code ec, const val&) {
                        BOOST_TEST(ec == webcpp::asio::error::operation_aborted);
                        ++called;
                    }));
    signal.emit(webcpp::asio::cancellation_type::none);
    BOOST_TEST_EQ(io.run_for(200ms), 0U);  // lint-run: a pending promise owns work
    BOOST_TEST(!io.stopped());
    BOOST_TEST_EQ(called, 0);
    signal.emit(webcpp::asio::cancellation_type::total);
    BOOST_TEST_EQ(io.run(), 1U);  // lint-run: drain the posted cancellation
    BOOST_TEST_EQ(called, 1);
}

void destruction_releases_the_handler() {
    const auto held = std::make_shared<int>(0);
    webcpp::asio::cancellation_signal signal;
    {
        webcpp::asio::io_context io;
        async_await(io.get_executor(), val::take_ownership(test_never_settles()),
                    webcpp::asio::bind_cancellation_slot(
                        signal.slot(), [held](boost::system::error_code, const val&) { ++*held; }));
        BOOST_TEST_GT(held.use_count(), 1);
    }
    BOOST_TEST_EQ(held.use_count(), 1);
    BOOST_TEST_EQ(*held, 0);
    BOOST_TEST(!signal.slot().has_handler());
    signal.emit(webcpp::asio::cancellation_type::total);
}

void settlement_after_destruction_finds_nothing() {
    int called = 0;
    {
        webcpp::asio::io_context io;
        async_await(io.get_executor(), val::take_ownership(test_promise_after(30, 1, false)),
                    [&](boost::system::error_code, const val&) { ++called; });
    }
    webcpp::asio::io_context observer;
    webcpp::asio::steady_timer timer(observer, 100ms);
    timer.async_wait([](boost::system::error_code) {});
    observer.run();  // lint-run: let the abandoned promise settle
    BOOST_TEST_EQ(called, 0);
}

void boundary_values_are_posted() {
    webcpp::asio::io_context io;
    bool initiated = false;
    int called = 0;
    auto promise = val::global("Promise").call<val>("resolve", 5);
    async_await(io.get_executor(), promise, [&](boost::system::error_code ec, const val& value) {
        BOOST_TEST(initiated);
        BOOST_TEST(!ec);
        BOOST_TEST_EQ(value.as<int>(), 5);
        ++called;
    });
    async_await(io.get_executor(), val(6), [&](boost::system::error_code ec, const val& value) {
        BOOST_TEST(initiated);
        BOOST_TEST(!ec);
        BOOST_TEST_EQ(value.as<int>(), 6);
        ++called;
    });
    auto rejected = val::global("Promise").call<val>("reject", val::undefined());
    async_await(io.get_executor(), rejected, [&](boost::system::error_code ec, const val& reason) {
        BOOST_TEST(initiated);
        BOOST_TEST(ec == error::promise_rejected);
        BOOST_TEST(reason.isUndefined());
        ++called;
    });
    BOOST_TEST_EQ(called, 0);
    initiated = true;
    io.run();  // lint-run: the test's event loop
    BOOST_TEST_EQ(called, 3);
}

void associated_executor_receives_success() {
    webcpp::asio::io_context source;
    webcpp::asio::io_context completion;
    int called = 0;
    const auto input = val(7);
    async_await(source.get_executor(), input,
                webcpp::asio::bind_executor(completion.get_executor(),
                                            [&](boost::system::error_code ec, const val& value) {
                                                BOOST_TEST(!ec);
                                                BOOST_TEST_EQ(value.as<int>(), 7);
                                                ++called;
                                            }));
    BOOST_TEST_EQ(completion.poll(), 0U);
    BOOST_TEST(!completion.stopped());

    source.run();      // lint-run: settle the operation and queue its completion
    completion.run();  // lint-run: deliver without restarting the associated context
    BOOST_TEST_EQ(called, 1);
    BOOST_TEST(completion.stopped());
}

void associated_executor_keeps_work() {
    webcpp::asio::io_context completion;
    int called = 0;
    {
        webcpp::asio::io_context source;
        webcpp::asio::cancellation_signal signal;
        const auto input = val::take_ownership(test_never_settles());
        async_await(source.get_executor(), input,
                    webcpp::asio::bind_executor(
                        completion.get_executor(),
                        webcpp::asio::bind_cancellation_slot(
                            signal.slot(), [&](boost::system::error_code ec, const val&) {
                                BOOST_TEST(ec == webcpp::asio::error::operation_aborted);
                                ++called;
                            })));
        BOOST_TEST_EQ(completion.poll(), 0U);
        BOOST_TEST(!completion.stopped());
        signal.emit(webcpp::asio::cancellation_type::total);
        source.run();      // lint-run: transfer cancellation to the associated executor
        completion.run();  // lint-run: deliver without restarting the associated context
        BOOST_TEST_EQ(called, 1);
    }
    completion.restart();
    {
        webcpp::asio::io_context source;
        const auto input = val::take_ownership(test_never_settles());
        async_await(
            source.get_executor(), input,
            webcpp::asio::bind_executor(completion.get_executor(),
                                        [&](boost::system::error_code, const val&) { ++called; }));
        BOOST_TEST_EQ(completion.poll(), 0U);
        BOOST_TEST(!completion.stopped());
    }
    BOOST_TEST_EQ(completion.poll(), 0U);
    BOOST_TEST(completion.stopped());
    BOOST_TEST_EQ(called, 1);
}

/**
 Standard-model executors that are not an io_context's own, as the wait's executor and as the
 handler's associated executor: a type-erased executor, and a strand over one, whose legacy
 work functions its inner executor lacks. The associated executor's work is held until the
 completion.
*/
void standard_executors_keep_work() {
    webcpp::asio::io_context source;
    webcpp::asio::io_context completion;
    const webcpp::asio::any_io_executor erased = source.get_executor();
    const auto erased_strand = webcpp::asio::make_strand(erased);
    const auto completion_strand =
        webcpp::asio::make_strand(webcpp::asio::any_io_executor(completion.get_executor()));
    int called = 0;
    // An executor that already tracks work, a temporary of the call: the wait keeps its own copy.
    async_await(webcpp::asio::prefer(source.get_executor(),
                                     webcpp::asio::execution::outstanding_work_t::tracked),
                val(0), [&](boost::system::error_code ec, const val& value) {
                    BOOST_TEST(!ec);
                    BOOST_TEST_EQ(value.as<int>(), 0);
                    ++called;
                });
    async_await(erased, val(1), [&](boost::system::error_code ec, const val& value) {
        BOOST_TEST(!ec);
        BOOST_TEST_EQ(value.as<int>(), 1);
        ++called;
    });
    async_await(erased_strand, val(2), [&](boost::system::error_code ec, const val& value) {
        BOOST_TEST(!ec);
        BOOST_TEST(erased_strand.running_in_this_thread());
        BOOST_TEST_EQ(value.as<int>(), 2);
        ++called;
    });
    async_await(source.get_executor(), val(3),
                webcpp::asio::bind_executor(
                    completion_strand, [&](boost::system::error_code ec, const val& value) {
                        BOOST_TEST(!ec);
                        BOOST_TEST(completion_strand.running_in_this_thread());
                        BOOST_TEST_EQ(value.as<int>(), 3);
                        ++called;
                    }));
    BOOST_TEST_EQ(completion.poll(), 0U);
    BOOST_TEST(!completion.stopped());
    source.run();      // lint-run: settle the operations and queue the strand's completion
    completion.run();  // lint-run: deliver without restarting the associated context
    BOOST_TEST_EQ(called, 4);
    BOOST_TEST(completion.stopped());
}

/** A legacy-model executor over an io_context's, which counts its outstanding work. */
class legacy_executor {
public:
    legacy_executor(webcpp::asio::io_context& context, int& started, int& finished) noexcept
        : context_(&context), started_(&started), finished_(&finished) {}

    [[nodiscard]] webcpp::asio::io_context& context() const noexcept { return *context_; }

    void on_work_started() const noexcept {
        ++*started_;
        context_->get_executor().on_work_started();
    }

    void on_work_finished() const noexcept {
        ++*finished_;
        context_->get_executor().on_work_finished();
    }

    template <class Function, class Allocator>
    void dispatch(Function&& function, const Allocator& allocator) const {
        context_->get_executor().dispatch(std::forward<Function>(function), allocator);
    }

    template <class Function, class Allocator>
    void post(Function&& function, const Allocator& allocator) const {
        context_->get_executor().post(std::forward<Function>(function), allocator);
    }

    template <class Function, class Allocator>
    void defer(Function&& function, const Allocator& allocator) const {
        context_->get_executor().defer(std::forward<Function>(function), allocator);
    }

    bool operator==(const legacy_executor& other) const noexcept = default;

private:
    webcpp::asio::io_context* context_;
    int* started_;
    int* finished_;
};

/** A handler whose associated executor is of the legacy model: its work is counted. */
void legacy_associated_executor_keeps_work() {
    webcpp::asio::io_context source;
    webcpp::asio::io_context completion;
    int started = 0;
    int finished = 0;
    int called = 0;
    async_await(source.get_executor(), val(4),
                webcpp::asio::bind_executor(legacy_executor(completion, started, finished),
                                            [&](boost::system::error_code ec, const val& value) {
                                                BOOST_TEST(!ec);
                                                BOOST_TEST_EQ(value.as<int>(), 4);
                                                ++called;
                                            }));
    BOOST_TEST_GE(started, 1);
    BOOST_TEST_EQ(completion.poll(), 0U);
    BOOST_TEST(!completion.stopped());
    source.run();      // lint-run: settle the operation and queue its completion
    completion.run();  // lint-run: deliver without restarting the associated context
    BOOST_TEST_EQ(called, 1);
    BOOST_TEST_EQ(started, finished);

    // The executor is a whole legacy executor: post and defer reach its context too.
    int ran = 0;
    legacy_executor const executor(completion, started, finished);
    webcpp::asio::post(executor, [&] { ++ran; });
    webcpp::asio::defer(executor, [&] { ++ran; });
    completion.restart();
    completion.run();  // lint-run: run the posted and the deferred function
    BOOST_TEST_EQ(ran, 2);
    BOOST_TEST_EQ(started, finished);
}

}  // namespace

int main() {
    standard_executors_keep_work();
    legacy_associated_executor_keeps_work();
    associated_executor_keeps_work();
    associated_executor_receives_success();
    resolved_and_rejected_promises();
    settlement_asks_nothing_of_a_refusal();
    completion_tokens_work();
    for (const auto kind : {
             webcpp::asio::cancellation_type::terminal,
             webcpp::asio::cancellation_type::partial,
             webcpp::asio::cancellation_type::total,
         }) {
        cancellation_completes_before_settlement(kind);
    }
    never_settling_promises_keep_work();
    destruction_releases_the_handler();
    settlement_after_destruction_finds_nothing();
    boundary_values_are_posted();
    return webcpp::test::exit_status(boost::report_errors());
}
