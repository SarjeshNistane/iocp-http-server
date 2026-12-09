#include "http_server/http_parser.hpp"

#include <exception>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{

using http_server::HttpMethod;
using http_server::HttpParseResult;
using http_server::HttpParseStatus;
using http_server::HttpParser;
using http_server::HttpParserLimits;
using http_server::HttpStatusCode;

void require(bool condition, std::string_view message)
{
    if (!condition)
    {
        throw std::runtime_error(std::string(message));
    }
}

HttpParseResult parse(std::string_view wire, HttpParserLimits limits = {})
{
    HttpParser parser(limits);
    return parser.feed(wire);
}

void require_error(std::string_view wire, HttpStatusCode expected, HttpParserLimits limits = {})
{
    const auto result = parse(wire, limits);
    require(result.status == HttpParseStatus::Error, "expected parser error");
    require(result.error == expected, "unexpected HTTP error status");
}

void parses_get_and_normalizes_headers()
{
    const auto result = parse(
        "GET /health?ready=1 HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "X-Mode:  active \t\r\n"
        "\r\n");
    require(result.status == HttpParseStatus::Complete, "GET should complete");
    require(result.requests.size() == 1, "expected one request");
    const auto& request = result.requests.front();
    require(request.method == HttpMethod::Get, "method should be GET");
    require(request.target == "/health?ready=1", "target should be preserved");
    require(request.keep_alive, "HTTP/1.1 should persist by default");
    require(request.headers.size() == 2, "expected two headers");
    require(request.headers[1].name == "x-mode", "header name should be lowercase");
    require(request.headers[1].value == "active", "optional whitespace should be trimmed");
}

void parses_fragmented_fixed_body()
{
    HttpParser parser;
    std::vector<http_server::HttpRequest> requests;
    const std::vector<std::string_view> fragments{
        "POST /echo HTTP/1.1\r\nHo",
        "st: localhost\r\nContent-Length: 5\r\n\r\nhe",
        "llo"
    };
    for (const auto fragment : fragments)
    {
        auto result = parser.feed(fragment);
        require(result.status != HttpParseStatus::Error, "fragmented request should remain valid");
        for (auto& request : result.requests)
        {
            requests.push_back(std::move(request));
        }
    }
    require(requests.size() == 1, "fragmented body should complete once");
    require(requests.front().body == "hello", "fragmented body should be reconstructed");
}

void parses_chunked_body_and_trailers()
{
    const std::string wire =
        "POST /echo HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Transfer-Encoding: Chunked\r\n"
        "\r\n"
        "4\r\nWiki\r\n"
        "5\r\npedia\r\n"
        "0\r\n"
        "X-Checksum: ok\r\n"
        "\r\n";
    HttpParser parser;
    std::vector<http_server::HttpRequest> requests;
    for (const char byte : wire)
    {
        auto result = parser.feed(std::string_view(&byte, 1));
        require(result.status != HttpParseStatus::Error, "chunked fragments should remain valid");
        for (auto& request : result.requests)
        {
            requests.push_back(std::move(request));
        }
    }
    require(requests.size() == 1, "expected one chunked request");
    require(requests.front().body == "Wikipedia", "chunks should be decoded");
    require(requests.front().headers.back().name == "x-checksum",
        "permitted trailer should be retained");
}

void parses_chunk_extensions_with_bws_and_leading_empty_line()
{
    // Valid chunk extensions (incl. BWS around separators) are ignored, and
    // one leading empty line before the request line is tolerated.
    const auto result = parse(
        "\r\n"
        "POST /echo HTTP/1.1\r\n"
        "Host: localhost\r\n"
        "Transfer-Encoding: chunked\r\n"
        "\r\n"
        "1 ; checksum = ok\r\nx\r\n"
        "0;done=yes\r\n\r\n");
    require(result.status == HttpParseStatus::Complete, "chunk extensions should be accepted");
    require(result.requests.size() == 1, "expected one request with chunk extensions");
    require(result.requests.front().body == "x", "chunk extension body should be decoded");
}

void parses_pipelined_requests_in_order()
{
    const auto result = parse(
        "GET /one HTTP/1.1\r\nHost: localhost\r\n\r\n"
        "HEAD /two HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n");
    require(result.status == HttpParseStatus::Complete, "pipelined requests should complete");
    require(result.requests.size() == 2, "both pipelined requests should be returned");
    require(result.requests[0].target == "/one", "first request order should be preserved");
    require(result.requests[1].method == HttpMethod::Head, "second method should be HEAD");
    require(!result.requests[1].keep_alive, "Connection: close should disable persistence");
}

void parses_ipv6_host_and_single_byte_fragments()
{
    HttpParser parser;
    const std::string wire = "GET /v1 HTTP/1.1\r\nHost: [2001:db8::1]:8080\r\n\r\n";
    HttpParseResult result;
    for (const char byte : wire)
    {
        result = parser.feed(std::string_view(&byte, 1));
        require(result.status != HttpParseStatus::Error, "single-byte fragments should parse");
    }
    require(result.requests.size() == 1, "single-byte fragments should complete one request");
    require(result.requests.front().target == "/v1", "target should survive byte fragmentation");
}

void rejects_malformed_and_ambiguous_framing()
{
    require_error(
        "GET / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1\r\n"
        "Content-Length: 1\r\n\r\nx",
        HttpStatusCode::BadRequest);
    require_error(
        "POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 1\r\n"
        "Transfer-Encoding: chunked\r\n\r\nx",
        HttpStatusCode::BadRequest);
    require_error(
        "POST / HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n"
        "1\r\nxX\n",
        HttpStatusCode::BadRequest);
    require_error("GET / HTTP/1.1\nHost: localhost\n\n", HttpStatusCode::BadRequest);
    require_error("GET / HTTP/1.1\r\n folded: value\r\nHost: localhost\r\n\r\n",
        HttpStatusCode::BadRequest);
}

void returns_deterministic_statuses_for_limits_and_unsupported_features()
{
    HttpParserLimits body_limits;
    body_limits.max_body_bytes = 3;
    require_error(
        "POST / HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\n\r\n",
        HttpStatusCode::PayloadTooLarge,
        body_limits);
    require_error(
        "POST / HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n"
        "4\r\nabcd\r\n0\r\n\r\n",
        HttpStatusCode::PayloadTooLarge,
        body_limits);

    HttpParserLimits header_limits;
    header_limits.max_header_bytes = 20;
    require_error("GET / HTTP/1.1\r\nHost: localhost\r\n\r\n",
        HttpStatusCode::HeaderFieldsTooLarge,
        header_limits);

    HttpParserLimits count_limits;
    count_limits.max_header_count = 1;
    require_error(
        "GET / HTTP/1.1\r\nHost: localhost\r\nX-Extra: value\r\n\r\n",
        HttpStatusCode::HeaderFieldsTooLarge,
        count_limits);

    HttpParserLimits chunk_metadata_limits;
    chunk_metadata_limits.max_chunk_metadata_bytes = 4;
    require_error(
        "POST / HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n"
        "1\r\nx\r\n0\r\n\r\n",
        HttpStatusCode::PayloadTooLarge,
        chunk_metadata_limits);

    require_error("PUT / HTTP/1.1\r\nHost: localhost\r\n\r\n",
        HttpStatusCode::NotImplemented);
    require_error("GET / HTTP/1.0\r\nHost: localhost\r\n\r\n",
        HttpStatusCode::HttpVersionNotSupported);
    require_error(
        "GET / HTTP/1.1\r\nHost: localhost\r\nExpect: 100-continue\r\n\r\n",
        HttpStatusCode::ExpectationFailed);
    require_error(
        "POST / HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: gzip\r\n\r\n",
        HttpStatusCode::NotImplemented);
}

void rejects_missing_host_bad_target_and_forbidden_trailers()
{
    require_error("GET / HTTP/1.1\r\n\r\n", HttpStatusCode::BadRequest);
    require_error("GET / HTTP/1.1\r\nHost: localhost:abc\r\n\r\n",
        HttpStatusCode::BadRequest);
    require_error("GET / HTTP/1.1\r\nHost: [::::]\r\n\r\n",
        HttpStatusCode::BadRequest);
    require_error("GET http://localhost/ HTTP/1.1\r\nHost: localhost\r\n\r\n",
        HttpStatusCode::BadRequest);
    require_error("GET /bad%2 HTTP/1.1\r\nHost: localhost\r\n\r\n",
        HttpStatusCode::BadRequest);
    require_error("GET /bad<path> HTTP/1.1\r\nHost: localhost\r\n\r\n",
        HttpStatusCode::BadRequest);
    require_error(
        "POST / HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n"
        "0\r\nContent-Length: 0\r\n\r\n",
        HttpStatusCode::BadRequest);
    require_error(
        "POST / HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n"
        "1;=invalid\r\nx\r\n0\r\n\r\n",
        HttpStatusCode::BadRequest);
}

void detects_truncated_input_and_can_reset()
{
    HttpParser parser;
    const auto partial = parser.feed("GET / HTTP/1.1\r\nHost: localhost\r\n");
    require(partial.status == HttpParseStatus::NeedMore, "partial request should need more data");
    const auto finished = parser.finish();
    require(finished.status == HttpParseStatus::Error, "truncated request should fail at EOF");
    require(finished.error == HttpStatusCode::BadRequest, "truncated request should be 400");

    parser.reset();
    const auto recovered = parser.feed("GET /ok HTTP/1.1\r\nHost: localhost\r\n\r\n");
    require(recovered.status == HttpParseStatus::Complete, "reset should allow a new request");
}

}

int main()
{
    const std::vector<std::pair<std::string_view, std::function<void()>>> tests{
        {"GET parsing", parses_get_and_normalizes_headers},
        {"fragmented fixed body", parses_fragmented_fixed_body},
        {"chunked body and trailers", parses_chunked_body_and_trailers},
        {"chunk extensions and leading empty line", parses_chunk_extensions_with_bws_and_leading_empty_line},
        {"pipelined requests", parses_pipelined_requests_in_order},
        {"IPv6 Host and single-byte fragments", parses_ipv6_host_and_single_byte_fragments},
        {"malformed framing", rejects_malformed_and_ambiguous_framing},
        {"status and limits", returns_deterministic_statuses_for_limits_and_unsupported_features},
        {"host, target, and trailers", rejects_missing_host_bad_target_and_forbidden_trailers},
        {"truncation and reset", detects_truncated_input_and_can_reset}
    };

    try
    {
        for (const auto& [name, test] : tests)
        {
            test();
            std::cout << "[pass] " << name << '\n';
        }
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[fail] " << exception.what() << '\n';
        return 1;
    }

    return 0;
}
