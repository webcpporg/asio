// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

// The browser bridge with its state at or above 2 GB (crypto fix-wave re-review, round 1, out of
// scope): the program links with memory growth to 4 GB and reserves 2 GB first, so that the
// io_context, its bridge and an event's name, allocated after, lie at addresses a signed 32-bit
// number reads as negative. The bridge's functions hold its address (webcpp_asio_function) and an
// event's name is read from memory (webcpp_asio_string): an event wait and a promise wait each
// complete with their value, as at a low address.
#include <boost/core/lightweight_test.hpp>
#include <webcpp/asio/browser/async_await.hpp>
#include <webcpp/asio/browser/async_wait_event.hpp>
#include <webcpp/asio/browser/bridge.hpp>
#include <webcpp/asio/io_context.hpp>
#include <webcpp/test/browser_values.hpp>
#include <webcpp/test/exit_status.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace {
using emscripten::val;

/** 2 GB, the first address a signed 32-bit number reads as negative. */
constexpr std::uintptr_t two_gigabytes = std::uintptr_t{1} << 31U;

/** Whether `object` lies at or above 2 GB. */
bool high(void const* object) {
    return reinterpret_cast<std::uintptr_t>(object) >= two_gigabytes;
}

/** Gives back the reservation, made uninitialized by std::allocator. */
struct reservation_release {
    std::size_t size = 0;

    void operator()(std::uint8_t* bytes) const noexcept {
        std::allocator<std::uint8_t>{}.deallocate(bytes, size);
    }
};
}  // namespace

int main() {
    std::size_t const reserved_size = two_gigabytes;
    std::unique_ptr<std::uint8_t, reservation_release> const reserved(
        std::allocator<std::uint8_t>{}.allocate(reserved_size), reservation_release{reserved_size});
    auto io = std::make_unique<webcpp::asio::io_context>();
    auto const& owner = webcpp::asio::use_service<webcpp::asio::browser::bridge>(*io);
    std::string_view const message = "message";
    std::vector<char> const name(message.begin(), message.end());
    BOOST_TEST(high(io.get()) && high(&owner) && high(name.data()));

    auto const target = val::take_ownership(test_event_target());
    int detail = 0;
    webcpp::asio::browser::async_wait_event(
        io->get_executor(), target, std::string_view(name.data(), name.size()),
        [&detail](boost::system::error_code ec, val const& event) {
            BOOST_TEST(!ec);
            detail = event["detail"].as<int>();
        });
    test_dispatch_after(target.as_handle(), 1, 23);
    int value = 0;
    webcpp::asio::browser::async_await(io->get_executor(),
                                       val::take_ownership(test_promise_after(1, 31, false)),
                                       [&value](boost::system::error_code ec, val const& result) {
                                           BOOST_TEST(!ec);
                                           value = result.as<int>();
                                       });
    io->run();  // lint-run: the test's event loop, until both waits completed
    BOOST_TEST_EQ(detail, 23);
    BOOST_TEST_EQ(value, 31);
    return webcpp::test::exit_status(boost::report_errors());
}
