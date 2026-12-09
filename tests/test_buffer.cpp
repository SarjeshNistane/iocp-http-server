#include "http_server/buffer.hpp"

#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace
{

using http_server::ByteBuffer;

void require(bool condition, std::string_view message)
{
    if (!condition)
    {
        throw std::runtime_error(std::string(message));
    }
}

std::string readable_string(const ByteBuffer& buffer)
{
    const auto bytes = buffer.readable();
    if (bytes.empty())
    {
        return {};
    }
    return {
        reinterpret_cast<const char*>(bytes.data()),
        bytes.size()
    };
}

void compacts_consumed_bytes_before_growing()
{
    ByteBuffer buffer(8, 4);
    require(buffer.append("abcd"), "initial append should fit");
    buffer.consume(3);
    require(buffer.ensure_writable(3), "consumed prefix should be reclaimed");

    const auto output = buffer.writable();
    require(output.size() == 3, "compaction should expose the full free tail");
    std::memcpy(output.data(), "efg", 3);
    buffer.commit_write(3);
    require(readable_string(buffer) == "defg", "compaction should preserve byte order");
}

void grows_only_within_the_configured_limit()
{
    ByteBuffer buffer(8, 2);
    require(buffer.append("ab"), "initial data should fit");
    require(buffer.append("cdef"), "buffer should grow for the additional data");
    require(buffer.capacity() <= buffer.max_capacity(), "capacity must stay within the bound");
    require(readable_string(buffer) == "abcdef", "growth should preserve existing bytes");

    ByteBuffer full(4, 4);
    require(full.append("1234"), "buffer should accept data up to its limit");
    require(!full.append("5"), "buffer should reject data beyond its limit");
    require(full.size() == 4, "failed append must not modify the buffer");
    require(readable_string(full) == "1234", "failed append must preserve existing data");
}

void supports_borrowed_wsabuf_views_and_commit()
{
    ByteBuffer buffer(16, 8);
    require(buffer.ensure_writable(4), "writable area should be available");

    const auto receive_view = buffer.writable_wsabuf();
    require(receive_view.len >= 4, "WSABUF should expose writable capacity");
    std::memcpy(receive_view.buf, "data", 4);
    buffer.commit_write(4);

    const auto send_view = buffer.readable_wsabuf();
    require(send_view.len == 4, "WSABUF should expose committed bytes");
    require(std::string_view(send_view.buf, send_view.len) == "data",
        "readable WSABUF should reference the buffered data");
}

void safely_appends_aliased_readable_data()
{
    ByteBuffer buffer(8, 3);
    require(buffer.append("abc"), "initial append should fit");
    const auto source = buffer.readable();
    require(buffer.append(source), "aliased append should survive buffer growth");
    require(readable_string(buffer) == "abcabc", "aliased append should duplicate the source");
}

void clear_retains_capacity_for_reuse()
{
    ByteBuffer buffer(16, 4);
    require(buffer.append("reuse"), "buffer should grow as needed");
    const auto capacity = buffer.capacity();
    buffer.clear();
    require(buffer.empty(), "clear should remove all readable data");
    require(buffer.capacity() == capacity, "clear should retain allocated storage");
    require(buffer.append("again"), "cleared buffer should be reusable");
    require(readable_string(buffer) == "again", "reused buffer should contain new data");
}

}

int main()
{
    try
    {
        compacts_consumed_bytes_before_growing();
        grows_only_within_the_configured_limit();
        supports_borrowed_wsabuf_views_and_commit();
        safely_appends_aliased_readable_data();
        clear_retains_capacity_for_reuse();
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[fail] " << exception.what() << '\n';
        return 1;
    }

    std::cout << "All byte buffer tests passed.\n";
    return 0;
}
