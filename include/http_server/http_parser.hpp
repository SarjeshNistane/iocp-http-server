#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace http_server
{

enum class HttpMethod
{
    Get,
    Head,
    Post
};

enum class HttpStatusCode : std::uint16_t
{
    InternalServerError = 500,
    ServiceUnavailable = 503,
    BadRequest = 400,
    RequestTimeout = 408,
    PayloadTooLarge = 413,
    ExpectationFailed = 417,
    HeaderFieldsTooLarge = 431,
    NotImplemented = 501,
    HttpVersionNotSupported = 505
};

struct HttpHeader
{
    std::string name;
    std::string value;
};

struct HttpRequest
{
    HttpMethod method{HttpMethod::Get};
    std::string target;
    std::vector<HttpHeader> headers;
    std::string body;
    bool keep_alive{true};
};

struct HttpParserLimits
{
    std::size_t max_request_line_bytes{8 * 1024};
    std::size_t max_header_bytes{16 * 1024};
    std::size_t max_body_bytes{1024 * 1024};
    std::size_t max_header_count{100};
    std::size_t max_chunk_line_bytes{1024};
    std::size_t max_chunk_metadata_bytes{64 * 1024};
};

enum class HttpParseStatus
{
    NeedMore,
    Complete,
    Error
};

struct HttpParseResult
{
    HttpParseStatus status{HttpParseStatus::NeedMore};
    std::vector<HttpRequest> requests;
    std::optional<HttpStatusCode> error;
};

class HttpParser
{
public:
    explicit HttpParser(HttpParserLimits limits = {});

    HttpParseResult feed(std::string_view bytes);
    HttpParseResult finish();
    void reset();
    bool is_in_request() const noexcept;
    bool is_reading_body() const noexcept;

private:
    enum class State
    {
        RequestLine,
        Headers,
        FixedBody,
        ChunkSize,
        ChunkData,
        ChunkDataTerminator,
        Trailers,
        Error
    };

    void consume_line_byte(char byte, HttpParseResult& result);
    void process_line(std::string_view line, HttpParseResult& result);
    void process_request_line(std::string_view line);
    void process_header_line(std::string_view line, bool trailer);
    void finish_headers(HttpParseResult& result);
    void process_chunk_size(std::string_view line);
    void complete_request(HttpParseResult& result);
    void fail(HttpStatusCode status);
    void reset_request();

    HttpParserLimits limits_;
    State state_{State::RequestLine};
    HttpRequest current_;
    std::string line_;
    std::size_t header_bytes_{0};
    std::size_t header_count_{0};
    std::size_t remaining_bytes_{0};
    std::size_t chunk_metadata_bytes_{0};
    std::size_t chunk_terminator_position_{0};
    bool saw_carriage_return_{false};
    bool host_seen_{false};
    bool content_length_seen_{false};
    bool transfer_encoding_seen_{false};
    bool expectation_seen_{false};
    bool upgrade_seen_{false};
    std::optional<std::size_t> content_length_;
    std::vector<std::string> transfer_codings_;
    std::optional<HttpStatusCode> error_;
};

}
