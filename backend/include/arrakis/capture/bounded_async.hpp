#pragma once

#include <boost/asio/error.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/system/system_error.hpp>

#include <chrono>

namespace arrakis::capture {

template <typename Start, typename Cancel>
void run_bounded_async(boost::asio::io_context& context, const std::chrono::milliseconds timeout,
                       Start&& start, Cancel&& cancel) {
    if (timeout <= std::chrono::milliseconds::zero())
        throw std::runtime_error("capture operation exceeded the total duration limit");
    context.restart();
    boost::asio::steady_timer timer(context);
    timer.expires_after(timeout);
    bool completed = false;
    bool timed_out = false;
    boost::system::error_code operation_error;
    timer.async_wait([&](const boost::system::error_code& error) {
        if (!error && !completed) {
            timed_out = true;
            cancel();
        }
    });
    start([&](const boost::system::error_code& error, auto&&...) {
        operation_error = error;
        completed = true;
        timer.cancel();
    });
    context.run();
    if (timed_out)
        throw boost::system::system_error(boost::asio::error::timed_out,
                                          "bounded capture websocket operation timed out");
    if (operation_error)
        throw boost::system::system_error(operation_error, "bounded capture websocket operation failed");
    if (!completed) throw std::runtime_error("capture websocket operation ended without completion");
}

}  // namespace arrakis::capture
