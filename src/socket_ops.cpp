#include "http_server/socket_ops.hpp"

#include <mswsock.h>
#include <system_error>

namespace http_server
{
namespace
{

std::error_code post_accept(SOCKET listener_socket, IoOperation& operation) noexcept
{
    // Cache the extension pointer: WSAIoctl lookup per posted accept is
    // needless syscall overhead on the accept hot path.
    static LPFN_ACCEPTEX accept_ex = [&]() noexcept -> LPFN_ACCEPTEX
    {
        GUID accept_ex_id = WSAID_ACCEPTEX;
        LPFN_ACCEPTEX fn = nullptr;
        DWORD bytes_returned = 0;
        if (WSAIoctl(
                listener_socket,
                SIO_GET_EXTENSION_FUNCTION_POINTER,
                &accept_ex_id,
                sizeof(accept_ex_id),
                &fn,
                sizeof(fn),
                &bytes_returned,
                nullptr,
                nullptr) == SOCKET_ERROR)
        {
            return nullptr;
        }
        return fn;
    }();
    if (accept_ex == nullptr)
    {
        return {WSAGetLastError(), std::system_category()};
    }

    const DWORD address_length = static_cast<DWORD>(sizeof(sockaddr_storage) + 16);
    DWORD bytes_received = 0;
    if (accept_ex(
            listener_socket,
            operation.accepted_socket,
            operation.accept_addresses.data(),
            0,
            address_length,
            address_length,
            &bytes_received,
            &operation))
    {
        return {};
    }

    const int error = WSAGetLastError();
    return error == WSA_IO_PENDING
        ? std::error_code{}
        : std::error_code(error, std::system_category());
}

}

WinsockRuntime::WinsockRuntime()
{
    WSADATA data{};
    const int result = WSAStartup(MAKEWORD(2, 2), &data);
    if (result != 0)
    {
        throw std::system_error(result, std::system_category(), "WSAStartup");
    }
    if (LOBYTE(data.wVersion) != 2 || HIBYTE(data.wVersion) != 2)
    {
        WSACleanup();
        throw std::system_error(WSAVERNOTSUPPORTED, std::system_category(), "WSAStartup version");
    }
    initialized_ = true;
}

WinsockRuntime::~WinsockRuntime()
{
    static_cast<void>(cleanup());
}

std::error_code WinsockRuntime::cleanup() noexcept
{
    if (!initialized_)
    {
        return {};
    }
    if (WSACleanup() == SOCKET_ERROR)
    {
        return {WSAGetLastError(), std::system_category()};
    }
    initialized_ = false;
    return {};
}

std::error_code SocketOps::post(SOCKET socket, IoOperation& operation) noexcept
{
    if (socket == INVALID_SOCKET)
    {
        return std::make_error_code(std::errc::invalid_argument);
    }

    if (operation.type == IoOperationType::Accept)
    {
        if (operation.accepted_socket == INVALID_SOCKET || operation.accept_addresses.empty())
        {
            return std::make_error_code(std::errc::invalid_argument);
        }
        return post_accept(socket, operation);
    }
    if (operation.buffer.buf == nullptr || operation.buffer.len == 0)
    {
        return std::make_error_code(std::errc::invalid_argument);
    }

    int result = SOCKET_ERROR;
    if (operation.type == IoOperationType::Receive)
    {
        DWORD flags = 0;
        result = WSARecv(
            socket,
            &operation.buffer,
            1,
            nullptr,
            &flags,
            &operation,
            nullptr);
    }
    else
    {
        result = WSASend(
            socket,
            &operation.buffer,
            1,
            nullptr,
            0,
            &operation,
            nullptr);
    }

    if (result == 0)
    {
        return {};
    }

    const int error = WSAGetLastError();
    if (error == WSA_IO_PENDING)
    {
        return {};
    }
    return {error, std::system_category()};
}

std::error_code SocketOps::update_accept_context(
    SOCKET accepted_socket,
    SOCKET listener_socket) noexcept
{
    if (accepted_socket == INVALID_SOCKET || listener_socket == INVALID_SOCKET)
    {
        return std::make_error_code(std::errc::invalid_argument);
    }
    if (setsockopt(
            accepted_socket,
            SOL_SOCKET,
            SO_UPDATE_ACCEPT_CONTEXT,
            reinterpret_cast<const char*>(&listener_socket),
            sizeof(listener_socket)) == SOCKET_ERROR)
    {
        return {WSAGetLastError(), std::system_category()};
    }
    return {};
}

}
