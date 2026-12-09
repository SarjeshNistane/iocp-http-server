#include "http_server/buffer.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace http_server
{

ByteBuffer::ByteBuffer(std::size_t max_capacity, std::size_t initial_capacity)
    : storage_(std::min(max_capacity, initial_capacity)),
      max_capacity_(max_capacity)
{
    if (max_capacity_ == 0)
    {
        throw std::invalid_argument("ByteBuffer maximum capacity must be non-zero.");
    }
}

std::size_t ByteBuffer::size() const noexcept
{
    return size_;
}

std::size_t ByteBuffer::capacity() const noexcept
{
    return storage_.size();
}

std::size_t ByteBuffer::max_capacity() const noexcept
{
    return max_capacity_;
}

bool ByteBuffer::empty() const noexcept
{
    return size_ == 0;
}

std::span<const std::byte> ByteBuffer::readable() const noexcept
{
    if (size_ == 0)
    {
        return {};
    }
    return {storage_.data() + head_, size_};
}

std::span<std::byte> ByteBuffer::writable() noexcept
{
    const auto tail = head_ + size_;
    if (tail == storage_.size())
    {
        return {};
    }
    return {storage_.data() + tail, storage_.size() - tail};
}

bool ByteBuffer::ensure_writable(std::size_t minimum_bytes)
{
    if (minimum_bytes > max_capacity_ - size_)
    {
        return false;
    }
    if (writable().size() >= minimum_bytes)
    {
        return true;
    }

    if (head_ != 0)
    {
        if (size_ != 0)
        {
            std::memmove(storage_.data(), storage_.data() + head_, size_);
        }
        head_ = 0;
        if (writable().size() >= minimum_bytes)
        {
            return true;
        }
    }

    const auto required = size_ + minimum_bytes;
    std::size_t new_capacity = storage_.size();
    if (new_capacity == 0)
    {
        new_capacity = 1;
    }
    while (new_capacity < required)
    {
        if (new_capacity > max_capacity_ / 2)
        {
            new_capacity = max_capacity_;
        }
        else
        {
            new_capacity *= 2;
        }
    }

    storage_.resize(new_capacity);
    return true;
}

bool ByteBuffer::append(std::span<const std::byte> bytes)
{
    if (bytes.empty())
    {
        return true;
    }

    std::vector<std::byte> aliased_copy;
    if (!storage_.empty())
    {
        const auto storage_begin = reinterpret_cast<std::uintptr_t>(storage_.data());
        const auto storage_end = storage_begin + storage_.size();
        const auto bytes_begin = reinterpret_cast<std::uintptr_t>(bytes.data());
        const auto bytes_end = bytes_begin + bytes.size();
        if (bytes_begin < storage_end && bytes_end > storage_begin)
        {
            aliased_copy.assign(bytes.begin(), bytes.end());
            bytes = aliased_copy;
        }
    }

    if (!ensure_writable(bytes.size()))
    {
        return false;
    }
    std::memcpy(writable().data(), bytes.data(), bytes.size());
    size_ += bytes.size();
    return true;
}

bool ByteBuffer::append(std::string_view bytes)
{
    const auto* data = reinterpret_cast<const std::byte*>(bytes.data());
    return append(std::span<const std::byte>(data, bytes.size()));
}

void ByteBuffer::commit_write(std::size_t bytes)
{
    if (bytes > writable().size())
    {
        throw std::out_of_range("ByteBuffer write exceeds available writable space.");
    }
    size_ += bytes;
}

void ByteBuffer::consume(std::size_t bytes)
{
    if (bytes > size_)
    {
        throw std::out_of_range("ByteBuffer consume exceeds readable data.");
    }
    head_ += bytes;
    size_ -= bytes;
    if (size_ == 0)
    {
        head_ = 0;
    }
}

void ByteBuffer::clear() noexcept
{
    head_ = 0;
    size_ = 0;
}

WSABUF ByteBuffer::readable_wsabuf() const noexcept
{
    const auto view = readable();
    const auto length = std::min<std::size_t>(
        view.size(), static_cast<std::size_t>(std::numeric_limits<ULONG>::max()));
    return {
        static_cast<ULONG>(length),
        const_cast<char*>(reinterpret_cast<const char*>(view.data()))
    };
}

WSABUF ByteBuffer::writable_wsabuf() noexcept
{
    const auto view = writable();
    const auto length = std::min<std::size_t>(
        view.size(), static_cast<std::size_t>(std::numeric_limits<ULONG>::max()));
    return {
        static_cast<ULONG>(length),
        reinterpret_cast<char*>(view.data())
    };
}

}
