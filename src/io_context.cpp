#include "http_server/io_context.hpp"

#include "http_server/connection.hpp"
#include "http_server/socket_ops.hpp"

#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <system_error>

namespace http_server
{
namespace
{

constexpr ULONG_PTR shutdown_completion_key = std::numeric_limits<ULONG_PTR>::max();

class PendingOperationGuard
{
public:
    explicit PendingOperationGuard(std::atomic_size_t& pending_operations)
        : pending_operations_(pending_operations)
    {
    }

    ~PendingOperationGuard()
    {
        pending_operations_.fetch_sub(1, std::memory_order_acq_rel);
    }

private:
    std::atomic_size_t& pending_operations_;
};

class ActiveWorkerGuard
{
public:
    explicit ActiveWorkerGuard(std::atomic_size_t& workers)
        : workers_(workers)
    {
    }

    ~ActiveWorkerGuard()
    {
        workers_.fetch_sub(1, std::memory_order_release);
    }

private:
    std::atomic_size_t& workers_;
};

}

IoOperation::IoOperation(
    std::shared_ptr<Connection> owner,
    IoOperationType operation_type,
    WSABUF view)
    : OVERLAPPED{},
      connection(std::move(owner)),
      type(operation_type),
      buffer(view)
{
}

IoOperation::~IoOperation()
{
    if (accepted_socket != INVALID_SOCKET)
    {
        closesocket(accepted_socket);
    }
}

IoContext::IoContext()
{
    completion_port_ = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
    if (completion_port_ == nullptr)
    {
        throw std::system_error(
            static_cast<int>(GetLastError()),
            std::system_category(),
            "CreateIoCompletionPort");
    }
}

IoContext::~IoContext()
{
    if (pending_operations() != 0
        || active_workers_.load(std::memory_order_acquire) != 0)
    {
        std::terminate();
    }
    if (completion_port_ != nullptr)
    {
        CloseHandle(completion_port_);
    }
}

std::error_code IoContext::associate_socket(SOCKET socket)
{
    if (socket == INVALID_SOCKET)
    {
        return std::make_error_code(std::errc::bad_file_descriptor);
    }

    std::lock_guard lock(submission_mutex_);
    if (stopping_)
    {
        return std::make_error_code(std::errc::operation_canceled);
    }
    if (CreateIoCompletionPort(
            reinterpret_cast<HANDLE>(socket),
            completion_port_,
            0,
            0) == nullptr)
    {
        return {static_cast<int>(GetLastError()), std::system_category()};
    }
    return {};
}

std::error_code IoContext::submit(
    SOCKET socket,
    std::unique_ptr<IoOperation> operation)
{
    if (socket == INVALID_SOCKET || !operation)
    {
        return std::make_error_code(std::errc::invalid_argument);
    }

    std::lock_guard lock(submission_mutex_);
    if (stopping_)
    {
        return std::make_error_code(std::errc::operation_canceled);
    }

    pending_operations_.fetch_add(1, std::memory_order_acq_rel);
    const auto op_type = operation->type;
    if (op_type == IoOperationType::Receive)
    {
        pending_receives_.fetch_add(1, std::memory_order_relaxed);
    }
    else if (op_type == IoOperationType::Send)
    {
        pending_sends_.fetch_add(1, std::memory_order_relaxed);
    }
    auto* raw_operation = operation.release();
    const auto error = SocketOps::post(socket, *raw_operation);
    if (error)
    {
        if (op_type == IoOperationType::Receive)
        {
            pending_receives_.fetch_sub(1, std::memory_order_relaxed);
        }
        else if (op_type == IoOperationType::Send)
        {
            pending_sends_.fetch_sub(1, std::memory_order_relaxed);
        }
        delete raw_operation;
        complete_operation();
    }
    return error;
}

void IoContext::run()
{
    active_workers_.fetch_add(1, std::memory_order_acq_rel);
    ActiveWorkerGuard worker_guard(active_workers_);
    while (dispatch_one())
    {
    }
}

std::error_code IoContext::request_stop(std::size_t worker_count)
{
    if (worker_count == 0)
    {
        return std::make_error_code(std::errc::invalid_argument);
    }

    std::lock_guard lock(submission_mutex_);
    if (!stopping_)
    {
        if (pending_operations() != 0)
        {
            return std::make_error_code(std::errc::operation_in_progress);
        }

        stopping_ = true;
        shutdown_worker_count_ = worker_count;
    }
    else if (shutdown_worker_count_ != worker_count)
    {
        return std::make_error_code(std::errc::invalid_argument);
    }

    // Sentinel count must match the live worker population; a mismatch
    // strands workers in GetQueuedCompletionStatus forever. (Zero live
    // workers is allowed: sentinels queue up for a later run(), as tests do.)
    const auto active = active_workers_.load(std::memory_order_acquire);
    if (active != 0 && worker_count != active)
    {
        return std::make_error_code(std::errc::invalid_argument);
    }

    while (shutdown_packets_posted_ < shutdown_worker_count_)
    {
        if (!PostQueuedCompletionStatus(completion_port_, 0, shutdown_completion_key, nullptr))
        {
            return {static_cast<int>(GetLastError()), std::system_category()};
        }
        ++shutdown_packets_posted_;
    }
    return {};
}

std::size_t IoContext::pending_operations() const noexcept
{
    return pending_operations_.load(std::memory_order_acquire);
}

std::size_t IoContext::pending_receives() const noexcept
{
    return pending_receives_.load(std::memory_order_relaxed);
}

std::size_t IoContext::pending_sends() const noexcept
{
    return pending_sends_.load(std::memory_order_relaxed);
}

std::uint64_t IoContext::completed_operations() const noexcept
{
    return completed_operations_.load(std::memory_order_relaxed);
}

bool IoContext::dispatch_one()
{
    DWORD bytes_transferred = 0;
    ULONG_PTR completion_key = 0;
    OVERLAPPED* overlapped = nullptr;
    const BOOL succeeded = GetQueuedCompletionStatus(
        completion_port_,
        &bytes_transferred,
        &completion_key,
        &overlapped,
        INFINITE);

    if (overlapped == nullptr)
    {
        if (succeeded && completion_key == shutdown_completion_key)
        {
            return false;
        }
        if (!succeeded)
        {
            throw std::system_error(
                static_cast<int>(GetLastError()),
                std::system_category(),
                "GetQueuedCompletionStatus");
        }
        throw std::system_error(
            std::make_error_code(std::errc::invalid_argument),
            "Unexpected null IOCP completion");
    }

    std::unique_ptr<IoOperation> operation(static_cast<IoOperation*>(overlapped));
    PendingOperationGuard pending_guard(pending_operations_);
    if (operation->type == IoOperationType::Receive)
    {
        pending_receives_.fetch_sub(1, std::memory_order_relaxed);
    }
    else if (operation->type == IoOperationType::Send)
    {
        pending_sends_.fetch_sub(1, std::memory_order_relaxed);
    }
    completed_operations_.fetch_add(1, std::memory_order_relaxed);
    const auto error = succeeded
        ? std::error_code{}
        : std::error_code(static_cast<int>(GetLastError()), std::system_category());
    try
    {
        if (operation->completion_handler)
        {
            operation->completion_handler(*operation, error, bytes_transferred);
        }
        else if (operation->connection)
        {
            operation->connection->on_completion(*operation, error, bytes_transferred);
        }
        else
        {
            throw std::system_error(
                std::make_error_code(std::errc::invalid_argument),
                "IOCP operation has no completion handler");
        }
    }
    catch (const std::exception& exception)
    {
        // A throwing handler/observer must close only its own connection,
        // never kill the worker (dead workers strand sentinels and hang
        // shutdown while their sockets stay open as zombies).
        std::cerr << "IOCP completion handler threw: " << exception.what() << '\n';
        if (operation->connection)
        {
            operation->connection->close(
                std::make_error_code(std::errc::io_error));
        }
    }
    catch (...)
    {
        std::cerr << "IOCP completion handler threw an unknown exception.\n";
        if (operation->connection)
        {
            operation->connection->close(
                std::make_error_code(std::errc::io_error));
        }
    }
    return true;
}

void IoContext::complete_operation() noexcept
{
    pending_operations_.fetch_sub(1, std::memory_order_acq_rel);
}

}
