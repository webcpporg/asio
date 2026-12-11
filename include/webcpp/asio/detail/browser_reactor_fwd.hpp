// Copyright (c) 2026 WebCpp.org
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// https://www.boost.org/LICENSE_1_0.txt)

#ifndef WEBCPP_ASIO_DETAIL_BROWSER_REACTOR_FWD_HPP
#define WEBCPP_ASIO_DETAIL_BROWSER_REACTOR_FWD_HPP

#include <webcpp/asio/detail/backend_select.hpp>

#include WEBCPP_ASIO_BACKEND_HEADER(detail/timer_scheduler_fwd.hpp)
#include WEBCPP_ASIO_BACKEND_HEADER(execution_context.hpp)

namespace webcpp::asio_backend {
WEBCPP_ASIO_BACKEND_INLINE_NAMESPACE_BEGIN

/**
 Every context of the backend reaches its reactor through this function, whatever the context's
 type and whatever asks, a timer, a descriptor or the scheduler: the one it makes is
 asio::detail::browser_reactor.

 Tip: the specialization is declared before anything could instantiate the generic function,
 because backend_select.hpp, without which no header of asio reaches the backend, includes this.
 A source that includes a generated header that uses the function (detail/backend/io_context.hpp)
 before an asio header does not compile; one that names the generated headers alone compiles,
 and where the generic function is inlined its contexts get the backend's plain reactor, which is
 why such a source is unsupported. The definition is the program's one (browser/src.hpp), and a
 program without it fails to link on this function.

 @param context The context.
 @return The context's reactor, made if it had none.
*/
template <>
detail::timer_scheduler& use_service<detail::timer_scheduler>(execution_context& context);

WEBCPP_ASIO_BACKEND_INLINE_NAMESPACE_END
}  // namespace webcpp::asio_backend

#endif  // WEBCPP_ASIO_DETAIL_BROWSER_REACTOR_FWD_HPP
