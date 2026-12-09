#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

#include <winsock2.h>

namespace http_server
{

class ByteBuffer
{
public:
    explicit ByteBuffer(std::size_t max_capacity, std::size_t initial_capacity = 4096);

    // Keep the buffer alive and unmodified until I/O using a borrowed view completes.
    std::size_t size() const noexcept;
    std::size_t capacity() const noexcept;
    std::size_t max_capacity() const noexcept;
    bool empty() const noexcept;

    std::span<const std::byte> readable() const noexcept;
    std::span<std::byte> writable() noexcept;
    bool ensure_writable(std::size_t minimum_bytes);
    bool append(std::span<const std::byte> bytes);
    bool append(std::string_view bytes);
    void commit_write(std::size_t bytes);
    void consume(std::size_t bytes);
    void clear() noexcept;

    WSABUF readable_wsabuf() const noexcept;
    WSABUF writable_wsabuf() noexcept;

private:
    std::vector<std::byte> storage_;
    std::size_t max_capacity_;
    std::size_t head_{0};
    std::size_t size_{0};
};

}
