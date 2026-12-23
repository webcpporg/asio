// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)
#include <boost/core/lightweight_test.hpp>
#include <webcpp/asio/bind_allocator.hpp>
#include <webcpp/asio/bind_cancellation_slot.hpp>
#include <webcpp/asio/bind_executor.hpp>
#include <webcpp/asio/cancellation_signal.hpp>
#include <webcpp/asio/deferred.hpp>
#include <webcpp/asio/io_context.hpp>
#include <webcpp/asio/ip/tcp.hpp>
#include <webcpp/test/exit_status.hpp>
#include "counting_allocator.hpp"

namespace {
void initiation_and_cancellation() {
    namespace asio = webcpp::asio;
    using tcp = webcpp::asio::ip::tcp;
    webcpp::asio::io_context context;
    webcpp::asio::io_context completions;
    tcp::resolver resolver(context);
    int completed = 0;
    auto lazy = resolver.async_resolve("localhost", "80", asio::deferred);
    BOOST_TEST_EQ(context.poll(), 0U);
    context.restart();
    std::move(lazy)(asio::bind_executor(
        completions.get_executor(),
        [&](boost::system::error_code ec, const tcp::resolver::results_type& result) {
            BOOST_TEST(!ec);
            BOOST_TEST(!result.empty());
            for (auto const& entry : result) {
                BOOST_TEST_EQ(entry.endpoint().port(), 80);
            }
            ++completed;
        }));
    BOOST_TEST_EQ(completed, 0);
    context.run();  // lint-run: the lookup must not invoke another executor's handler
    BOOST_TEST_EQ(completed, 0);
    completions.run();  // lint-run: deliver on the associated executor
    BOOST_TEST_EQ(completed, 1);

    context.restart();
    resolver.async_resolve(
        "localhost", "80",
        [&](boost::system::error_code ec, const tcp::resolver::results_type& result) {
            BOOST_TEST_EQ(ec, asio::error::operation_aborted);
            BOOST_TEST(result.empty());
            ++completed;
        });
    resolver.cancel();
    context.run();  // lint-run: cancellation before the lookup starts
    BOOST_TEST_EQ(completed, 2);

    context.restart();
    asio::cancellation_signal cancel;
    resolver.async_resolve(
        "localhost", "80",
        asio::bind_cancellation_slot(cancel.slot(), [&](boost::system::error_code ec,
                                                        const tcp::resolver::results_type& result) {
            BOOST_TEST_EQ(ec, asio::error::operation_aborted);
            BOOST_TEST(result.empty());
            ++completed;
        }));
    cancel.emit(asio::cancellation_type::all);
    context.run();  // lint-run: per-operation cancellation
    BOOST_TEST_EQ(completed, 3);

    context.restart();
    resolver.async_resolve(
        "127.0.0.1", "443", tcp::resolver::numeric_host,
        [&](boost::system::error_code ec, const tcp::resolver::results_type& result) {
            BOOST_TEST(!ec);
            BOOST_TEST_EQ(result.size(), 1U);
            if (!result.empty()) {
                BOOST_TEST_EQ(result.begin()->endpoint().port(), 443);
            }
            ++completed;
        });
    context.run();  // lint-run: numeric addresses never require DNS
    BOOST_TEST_EQ(completed, 4);
}

void concurrent_lookups() {
    using tcp = webcpp::asio::ip::tcp;
    webcpp::asio::io_context context;
    tcp::resolver resolver(context);
    int http = 0;
    int https = 0;
    const auto check = [](int& count, unsigned short port) {
        return [&count, port](boost::system::error_code ec,
                              const tcp::resolver::results_type& result) {
            BOOST_TEST(!ec);
            BOOST_TEST(!result.empty());
            for (const auto& entry : result) {
                BOOST_TEST_EQ(entry.endpoint().port(), port);
            }
            ++count;
        };
    };
    resolver.async_resolve("localhost", "80", check(http, 80));
    resolver.async_resolve("localhost", "443", check(https, 443));
    BOOST_TEST_EQ(http + https, 0);
    context.run();  // lint-run: drain both independent lookups on the same resolver
    BOOST_TEST_EQ(http, 1);
    BOOST_TEST_EQ(https, 1);
    context.restart();
    BOOST_TEST_EQ(context.poll(), 0U);
}

void cancellation_after_poll() {
    namespace asio = webcpp::asio;
    using tcp = webcpp::asio::ip::tcp;
    webcpp::asio::io_context context;
    tcp::resolver resolver(context);
    int completed = 0;
    bool cancellation_requested = false;
    resolver.async_resolve(
        "localhost", "80",
        [&](boost::system::error_code ec, const tcp::resolver::results_type& result) {
            if (cancellation_requested) {
                BOOST_TEST_EQ(ec, asio::error::operation_aborted);
                BOOST_TEST(result.empty());
            } else {
                BOOST_TEST(!ec);
                BOOST_TEST(!result.empty());
            }
            ++completed;
        });
    // A ready host result may be delivered by this same call.
    BOOST_TEST_EQ(context.poll_one(), 1U);
    cancellation_requested = true;
    resolver.cancel();
    context.run();  // lint-run: cancel only a lookup still pending after the first context turn
    BOOST_TEST_EQ(completed, 1);
}

void resources_and_errors() {
    namespace asio = webcpp::asio;
    using tcp = webcpp::asio::ip::tcp;
    webcpp::asio::io_context context;
    tcp::resolver resolver(context);
    int completed = 0;
    resolver.async_resolve(
        "localhost", "80", tcp::resolver::canonical_name,
        [&](boost::system::error_code ec, const tcp::resolver::results_type& result) {
            BOOST_TEST_EQ(ec, asio::error::operation_not_supported);
            BOOST_TEST(result.empty());
            ++completed;
        });
    context.run();  // lint-run: unsupported flags fail deliberately and asynchronously
    BOOST_TEST_EQ(completed, 1);
    context.restart();
    counts allocations;
    resolver.async_resolve(
        "localhost", "80",
        asio::bind_allocator(
            allocator<void>(allocations),
            [&](boost::system::error_code ec, const tcp::resolver::results_type& result) {
                BOOST_TEST(!ec);
                BOOST_TEST(!result.empty());
                BOOST_TEST(allocations.allocations >=
                           2);                        // Operation and endpoint scratch storage.
                BOOST_TEST_EQ(allocations.live, 0U);  // Scratch storage is freed before the upcall.
                ++completed;
            }));
    context.run();  // lint-run: verify associated allocation and deallocation before completion
    BOOST_TEST_EQ(completed, 2);

    context.restart();
    resolver.async_resolve(
        "invalid host name", "80",
        [&](boost::system::error_code ec, const tcp::resolver::results_type& result) {
            BOOST_TEST(ec == asio::error::invalid_argument || ec == asio::error::host_not_found);
            BOOST_TEST(result.empty());
            ++completed;
        });
    context.run();  // lint-run: malformed names report a value without an initiation-time failure
    BOOST_TEST_EQ(completed, 3);
}

void context_shutdown() {
    using tcp = webcpp::asio::ip::tcp;
    bool abandoning = false;
    int delivered = 0;
    {
        webcpp::asio::io_context abandoned;
        tcp::resolver pending(abandoned);
        pending.async_resolve(
            "localhost", "80",
            [&](boost::system::error_code ec, const tcp::resolver::results_type& result) {
                BOOST_TEST(!abandoning);
                BOOST_TEST(!ec);
                BOOST_TEST(!result.empty());
                ++delivered;
            });
        BOOST_TEST_EQ(abandoned.poll_one(), 1U);
        abandoning = true;
    }
    BOOST_TEST_LE(delivered, 1);
}

}  // namespace

int main() {
    initiation_and_cancellation();
    concurrent_lookups();
    cancellation_after_poll();
    resources_and_errors();
    context_shutdown();
    return webcpp::test::exit_status(boost::report_errors());
}
