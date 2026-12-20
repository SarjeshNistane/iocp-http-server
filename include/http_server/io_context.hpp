#pragma once

#include <winsock2.h>
#include <windows.h>

#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <system_error>
#include <vector>

namespace http_server
{

class Connection;
class SocketOps;

enum class IoOperationType
{
    Receive,
    Send,
    Accept
};

struct IoOperation : OVERLAPPED
{
    IoOperation(std::shared_ptr<Connection> owner, IoOperationType operation_type, WSABUF view);
    ~IoOperation();

    std::shared_ptr<Connection> connection;
    IoOperationType type;
    WSABUF buffer;
    SOCKET accepted_socket{INVALID_SOCKET};
    std::vector<char> accept_addresses;
    std::function<void(IoOperation&, std::error_code, DWORD)> completion_handler;
};

class IoContext
{
public:
    IoContext();
    // Destruction is invalid while operations or worker loops are still active.
    ~IoContext();

    IoContext(const IoContext&) = delete;
    IoContext& operator=(const IoContext&) = delete;

    std::error_code associate_socket(SOCKET socket);
    std::error_code submit(SOCKET socket, std::unique_ptr<IoOperation> operation);
    // Run once per worker thread; request_stop must receive the number of running workers.
    void run();
    // Close active connections and drain their completions before requesting worker shutdown.
    std::error_code request_stop(std::size_t worker_count = 1);
    std::size_t pending_operations() const noexcept;
    std::size_t pending_receives() const noexcept;
    std::size_t pending_sends() const noexcept;
    std::uint64_t completed_operations() const noexcept;

private:
    friend class SocketOps;

    bool dispatch_one();
    void complete_operation() noexcept;

    HANDLE completion_port_{nullptr};
    mutable std::mutex submission_mutex_;
    std::atomic_size_t pending_operations_{0};
    std::atomic_size_t pending_receives_{0};
    std::atomic_size_t pending_sends_{0};
    std::atomic_uint64_t completed_operations_{0};
    std::atomic_size_t active_workers_{0};
    std::size_t shutdown_worker_count_{0};
    std::size_t shutdown_packets_posted_{0};
    bool stopping_{false};
};

}
