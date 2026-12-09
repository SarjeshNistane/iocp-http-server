#pragma once

#include "http_server/io_context.hpp"

#include <system_error>

namespace http_server
{

class WinsockRuntime
{
public:
    WinsockRuntime();
    ~WinsockRuntime();

    WinsockRuntime(const WinsockRuntime&) = delete;
    WinsockRuntime& operator=(const WinsockRuntime&) = delete;

    std::error_code cleanup() noexcept;

private:
    bool initialized_{false};
};

class SocketOps
{
public:
    static std::error_code post(SOCKET socket, IoOperation& operation) noexcept;
    static std::error_code update_accept_context(SOCKET accepted_socket, SOCKET listener_socket) noexcept;
};

}
