// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

#ifndef WEBCPP_ASIO_BROWSER_ASYNC_AWAIT_HPP
#define WEBCPP_ASIO_BROWSER_ASYNC_AWAIT_HPP

#include <webcpp/asio/config.hpp>

#if !WEBCPP_ASIO_HAS_BROWSER_BRIDGE
#error \
    "webcpp::asio::browser::async_await requires the Emscripten browser bridge; use native/WASI Asio operations on this target"
#else

#include WEBCPP_ASIO_BACKEND_HEADER(any_io_executor.hpp)  // lint-world: the operation's executor
#include WEBCPP_ASIO_BACKEND_HEADER(append.hpp)  // lint-world: preserve handler associations when posting values
#include WEBCPP_ASIO_BACKEND_HEADER(associated_allocator.hpp)  // lint-world: operation storage belongs to its handler
#include WEBCPP_ASIO_BACKEND_HEADER(associated_cancellation_slot.hpp)  // lint-world: cancel an outstanding operation
#include WEBCPP_ASIO_BACKEND_HEADER(associated_executor.hpp)  // lint-world: retain the handler executor while pending
#include WEBCPP_ASIO_BACKEND_HEADER(async_result.hpp)  // lint-world: completion token initiation
#include WEBCPP_ASIO_BACKEND_HEADER(error.hpp)         // lint-world: Asio's cancellation error
#include WEBCPP_ASIO_BACKEND_HEADER(execution.hpp)  // lint-world: tell a standard-model executor from a legacy one
#include WEBCPP_ASIO_BACKEND_HEADER(executor_work_guard.hpp)  // lint-world: keep both contexts alive until completion
#include WEBCPP_ASIO_BACKEND_HEADER(prefer.hpp)  // lint-world: track work on a standard-model executor
#include WEBCPP_ASIO_BACKEND_HEADER(post.hpp)  // lint-world: completions only post to the event loop
#include <boost/smart_ptr/allocate_unique.hpp>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>
#include <webcpp/asio/browser/bridge.hpp>
#include <webcpp/asio/browser/error.hpp>

namespace webcpp::asio::browser {
namespace detail {
/**
 The outstanding work a pending wait holds on the handler's associated executor: a standard-model
 executor's own, `prefer(executor, outstanding_work.tracked)`, as Asio's composed operations hold
 it, so that a strand over a type-erased executor, whose inner executor has no legacy work
 functions, keeps its context alive; a legacy-model executor's `executor_work_guard`.
*/
template <class Executor,
          bool Standard = ::webcpp::asio_backend::execution::is_executor<Executor>::value>
struct completion_work {
    /**
     The tracked executor, by value: `prefer` gives the executor itself, a reference, when it
     already tracks work.
    */
    using type = std::decay_t<decltype(::webcpp::asio_backend::prefer(
        std::declval<const Executor&>(),
        ::webcpp::asio_backend::execution::outstanding_work_t::tracked))>;

    /** Starts the work on executor. */
    static type make(const Executor& executor) {
        return ::webcpp::asio_backend::prefer(
            executor, ::webcpp::asio_backend::execution::outstanding_work_t::tracked);
    }
};

/** A legacy-model executor's work: its guard. */
template <class Executor>
struct completion_work<Executor, false> {
    /** The guard. */
    using type = ::webcpp::asio_backend::executor_work_guard<Executor>;

    /** Starts the work on executor. */
    static type make(const Executor& executor) { return type(executor); }
};

#ifdef __EMSCRIPTEN_PTHREADS__
/**
 What the refusal of another thread's io_context reaches: a wait never registered with a bridge,
 refused or discarded through these calls of its own, so that a settlement's deliver asks nothing
 about a refusal. A virtual call, as deliver is, which the posted refusal makes on the context's
 thread.
*/
class refusable {
public:
    /** Completes the wait with other_thread and an undefined value, posted. */
    virtual void refuse() = 0;

    /** Destroys the wait without calling its handler: its context shut down first. */
    virtual void discard() noexcept = 0;

protected:
    /** Constructs a refusable wait. */
    refusable() = default;
    /** Destroys a refusable wait, which only its owner does. */
    ~refusable() = default;
    /** Copies a refusable wait. */
    refusable(const refusable&) = default;
    /**
     Copies a refusable wait.

     @return This wait.
    */
    refusable& operator=(const refusable&) = default;
};

/** A Promise wait's second base: with pthreads, a refusable wait. */
using refusal_base = refusable;
#else
/** Without pthreads no wait is refused: an empty base, and no refusal's code in any program. */
struct no_refusal {};

/** A Promise wait's second base: without pthreads, nothing. */
using refusal_base = no_refusal;
#endif

/**
 One Promise wait, owned by its bridge until completion or shutdown; with pthreads a refusable wait
 too. Without pthreads no wait is refused, and no program carries the refusal's code.
*/
template <class Handler, class Executor>
class await_operation final : public registration, public refusal_base {
    using completion_executor = ::webcpp::asio_backend::associated_executor_t<Handler, Executor>;

public:
    /** Allocates this operation with the handler's associated allocator. */
    using storage_allocator =
        std::allocator_traits<::webcpp::asio_backend::associated_allocator_t<Handler>>::
            template rebind_alloc<await_operation>;

    /** Constructs a pending wait that owns outstanding work on executor. */
    await_operation(bridge& owner, const Executor& executor, Handler handler)
        : bridge_(owner),
          work_(::webcpp::asio_backend::prefer(
              executor, ::webcpp::asio_backend::execution::outstanding_work_t::tracked)),
          completion_work_(completion_work<completion_executor>::make(
              ::webcpp::asio_backend::get_associated_executor(handler, executor))),
          handler_(std::move(handler)) {}

    /** Removes a registered wait, including when initiation throws. */
    ~await_operation() {
        if (id_ != 0) {
            bridge_.remove(id_);
            ::webcpp::asio_backend::get_associated_cancellation_slot(handler_).clear();
        }
    }

    /** Not copyable: the bridge and cancellation callback refer to this address. */
    await_operation(const await_operation&) = delete;
    /** Not copy-assignable: the registration has one owner. */
    await_operation& operator=(const await_operation&) = delete;
    /** Not movable: registered callbacks refer to this address. */
    await_operation(await_operation&&) = delete;
    /** Not move-assignable: registered callbacks refer to this address. */
    await_operation& operator=(await_operation&&) = delete;

    /** Registers settlement and cancellation reactions for promise. */
    void start(const emscripten::val& promise) {
        id_ = bridge_.add(*this);
        auto slot = ::webcpp::asio_backend::get_associated_cancellation_slot(handler_);
        if (slot.is_connected()) {
            slot.assign([this](::webcpp::asio_backend::cancellation_type kind) {
                if ((kind & ::webcpp::asio_backend::cancellation_type::all) !=
                    ::webcpp::asio_backend::cancellation_type::none) {
                    complete(::webcpp::asio_backend::error::operation_aborted,
                             emscripten::val::undefined());
                }
            });
        }
        webcpp_asio_await(promise.as_handle(), bridge_.function(id_).as_handle());
    }

    /** Posts the resolved value or rejection reason and releases this registration. */
    bool deliver(const emscripten::val& envelope) override {
        const bool fulfilled = envelope["ok"].as<bool>();
        complete(fulfilled ? boost::system::error_code()
                           : error::make_error_code(error::promise_rejected),
                 envelope["value"]);
        return true;
    }

    /** Destroys the pending handler without calling it when its context shuts down. */
    void shutdown() noexcept override {
        destroy(storage_allocator(::webcpp::asio_backend::get_associated_allocator(handler_)));
    }

#ifdef __EMSCRIPTEN_PTHREADS__
    /** Completes the refused wait with other_thread and undefined, made on this thread. */
    void refuse() override {
        complete(error::make_error_code(error::other_thread), emscripten::val::undefined());
    }

    /** Destroys the refused wait without calling its handler. */
    void discard() noexcept override { shutdown(); }
#endif

private:
    /** Removes registration before freeing state and posting its completion. */
    void complete(boost::system::error_code ec, emscripten::val value) {
        ::webcpp::asio_backend::get_associated_cancellation_slot(handler_).clear();
        bridge_.remove(id_);
        id_ = 0;
        const storage_allocator allocator(
            ::webcpp::asio_backend::get_associated_allocator(handler_));
        const auto cleanup = [allocator](await_operation* operation) {
            operation->destroy(allocator);
        };
        std::unique_ptr<await_operation, decltype(cleanup)> owned(this, cleanup);
        auto handler = std::move(handler_);
        const auto executor = work_;
        const auto completion_work = completion_work_;
        owned.reset();
        ::webcpp::asio_backend::post(
            executor, ::webcpp::asio_backend::append(std::move(handler), ec, std::move(value)));
    }

    /** Destroys and deallocates this wait through its associated allocator. */
    void destroy(storage_allocator allocator) noexcept {
        std::allocator_traits<storage_allocator>::destroy(allocator, this);
        std::allocator_traits<storage_allocator>::deallocate(allocator, this, 1);
    }

    bridge& bridge_;
    // By value: `prefer` gives an executor that already tracks work itself, a reference.
    std::decay_t<decltype(::webcpp::asio_backend::prefer(
        std::declval<Executor>(), ::webcpp::asio_backend::execution::outstanding_work_t::tracked))>
        work_;
    completion_work<completion_executor>::type completion_work_;
    Handler handler_;
    std::uint64_t id_ = 0;
};

#ifdef __EMSCRIPTEN_PTHREADS__
/**
 The refusal of a wait asked of another thread's io_context, posted to that context: on its thread
 it refuses the operation, which completes with other_thread and an undefined value made there, so
 that no emscripten::val is made, held or read on a thread that does not own it. Destroyed without
 running (its context shut down first), it discards the operation, as the bridge shuts a pending
 wait down.
*/
class refused_delivery {
public:
    /** Takes `refused`, an operation never registered with a bridge. */
    explicit refused_delivery(refusable* refused) noexcept : operation_(refused) {}

    /** Moves the delivery; the source owns no operation. */
    refused_delivery(refused_delivery&& moved_from) noexcept
        : operation_(std::exchange(moved_from.operation_, nullptr)) {}

    /** Not copyable: one delivery owns its operation. */
    refused_delivery(const refused_delivery&) = delete;
    /** Not copy-assignable. */
    refused_delivery& operator=(const refused_delivery&) = delete;
    /** Not move-assignable. */
    refused_delivery& operator=(refused_delivery&&) = delete;

    /** Discards an operation it still owns, without calling its handler. */
    ~refused_delivery() {
        if (operation_ != nullptr) {
            operation_->discard();
        }
    }

    /** Refuses the operation, on the context's thread. */
    void operator()() { std::exchange(operation_, nullptr)->refuse(); }

private:
    refusable* operation_;
};
#endif

/** Allocates and starts a wait once the completion token initiates it. */
struct initiate_await {
    /**
     Starts the operation with handler, executor and promise; refused, posted, where the
     executor's io_context belongs to another thread, before any registration or JavaScript call.
    */
    template <class Handler, class Executor>
    void operator()(Handler&& handler, const Executor& executor,
                    const emscripten::val& promise) const {
        using operation = await_operation<std::decay_t<Handler>, Executor>;
        auto& context =
            ::webcpp::asio_backend::query(executor, ::webcpp::asio_backend::execution::context);
        auto& owner = ::webcpp::asio_backend::use_service<bridge>(context);
        const typename operation::storage_allocator allocator(
            ::webcpp::asio_backend::get_associated_allocator(handler));
        auto pending = boost::allocate_unique<operation>(allocator, owner, executor,
                                                         std::forward<Handler>(handler));
#ifdef __EMSCRIPTEN_PTHREADS__
        if (!owner.owned_by_current_thread()) {
            ::webcpp::asio_backend::post(executor, refused_delivery(pending.release().ptr()));
            return;
        }
#endif
        pending->start(promise);
        (void)pending.release();
    }
};
}  // namespace detail

/**
 Whether the calling thread is the one whose io_context `executor` names: the thread that made it,
 the only thread whose promises its waits can take (with pthreads; always true without).

 @tparam Executor The executor's type, concrete or type-erased.
 @param executor An executor of an io_context, concrete or type-erased, or a strand on one.
 @return Whether `async_await` with it may be called here.
*/
template <class Executor>
[[nodiscard]] bool on_context_thread(const Executor& executor) {
    auto& context =
        ::webcpp::asio_backend::query(executor, ::webcpp::asio_backend::execution::context);
    return ::webcpp::asio_backend::use_service<bridge>(context).owned_by_current_thread();
}

/**
 Asynchronously receives a JavaScript Promise's value or rejection reason.

 Completion is posted through the bridge, never invoked inline. Terminal,
 partial or total cancellation posts operation_aborted and undefined; it does
 not cancel the JavaScript Promise. A pending wait owns outstanding work.
 Destroying its context destroys its handler without calling it. Operation
 storage uses the handler's associated allocator. With pthreads, an executor
 of an io_context another thread made completes there with other_thread and
 undefined, posted, the promise not awaited: its JavaScript value lives in the
 calling thread's realm (see on_context_thread). That refusal clears the
 handler's cancellation slot on the context's thread; Asio's slots are not
 thread-safe, so that a signal bound to it is emitted on that thread.

 @tparam Executor The concrete or type-erased executor of the owning context.
 @tparam CompletionToken A token for void(boost::system::error_code, emscripten::val).
 @param executor The executor whose context owns the wait.
 @param promise A Promise or a value normalized by JavaScript Promise.resolve.
 @param token The completion token.
 @return The result determined by token.
 @see "Promises and events", in the guide.
*/
template <class CompletionToken, class Executor = ::webcpp::asio_backend::any_io_executor>
auto async_await(const Executor& executor, emscripten::val promise, CompletionToken&& token) {
    return ::webcpp::asio_backend::async_initiate<CompletionToken,
                                                  void(boost::system::error_code, emscripten::val)>(
        detail::initiate_await{}, token, executor, std::move(promise));
}
}  // namespace webcpp::asio::browser

#endif  // WEBCPP_ASIO_HAS_BROWSER_BRIDGE
#endif  // WEBCPP_ASIO_BROWSER_ASYNC_AWAIT_HPP
