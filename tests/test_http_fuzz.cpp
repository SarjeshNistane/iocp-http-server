#include "http_server/http_parser.hpp"

#include <cstdint>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace
{

using http_server::HttpParseStatus;
using http_server::HttpParser;
using http_server::HttpParserLimits;

void require(bool condition, std::string_view message)
{
    if (!condition)
    {
        throw std::runtime_error(std::string(message));
    }
}

std::vector<std::string> seed_corpus()
{
    return {
        "GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n",
        "HEAD /health HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\n\r\n",
        "POST /echo HTTP/1.1\r\nHost: 127.0.0.1:8080\r\nContent-Length: 5\r\n\r\nhello",
        "POST /echo HTTP/1.1\r\nHost: [::1]:8080\r\nTransfer-Encoding: chunked\r\n\r\n5\r\nhello\r\n0\r\n\r\n",
        "POST /echo HTTP/1.1\r\nHost: example.com\r\nTransfer-Encoding: chunked\r\n\r\n3;ext=val\r\nabc\r\n0\r\nX-Trailer: 1\r\n\r\n",
        "GET /a HTTP/1.1\r\nHost: localhost\r\n\r\nGET /b HTTP/1.1\r\nHost: localhost\r\n\r\n",
        "POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n",
        "POST /echo HTTP/1.1\r\nHost: localhost\r\nContent-Length: 2\r\nContent-Length: 2\r\n\r\nhi",
        "GET / HTTP/1.0\r\nHost: localhost\r\n\r\n",
        "TRACE / HTTP/1.1\r\nHost: localhost\r\n\r\n",
        "GET /bad\nHost: localhost\r\n\r\n",
        "GET / HTTP/1.1\r\nHost: localhost\r\n obs-fold: bad\r\n\r\n",
        "POST / HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\nFFFFFFFFFFFFFFFF\r\n\r\n",
    };
}

void run_single_and_fragmented(
    std::string_view input,
    const HttpParserLimits& limits,
    std::size_t chunk_size)
{
    HttpParser parser(limits);
    std::size_t offset = 0;
    std::size_t total_body = 0;
    while (offset < input.size())
    {
        const auto len = std::min(chunk_size, input.size() - offset);
        const auto result = parser.feed(input.substr(offset, len));
        offset += len;
        for (const auto& req : result.requests)
        {
            require(req.body.size() <= limits.max_body_bytes,
                "parser allowed body exceeding max_body_bytes");
            total_body += req.body.size();
        }
        if (result.status == HttpParseStatus::Error)
        {
            require(result.error.has_value(), "error result must provide HTTP status code");
            return;
        }
    }
    const auto finished = parser.finish();
    if (finished.status == HttpParseStatus::Error)
    {
        require(finished.error.has_value(), "finish error result must provide HTTP status code");
    }
    static_cast<void>(total_body);
}

std::string mutate(const std::string& base, std::mt19937_64& rng)
{
    std::string out = base;
    const int ops = static_cast<int>(1 + (rng() % 4));
    for (int i = 0; i < ops; ++i)
    {
        const auto choice = rng() % 5;
        if (choice == 0 && !out.empty())
        {
            // Flip/replace random byte.
            const auto pos = static_cast<std::size_t>(rng() % out.size());
            out[pos] = static_cast<char>(rng() % 256);
        }
        else if (choice == 1)
        {
            // Insert control or delimiter byte.
            static constexpr char alphabet[] = "\r\n\t :;,=/;[]019abcdefABCDEFG\"\\";
            const auto pos = out.empty() ? 0 : static_cast<std::size_t>(rng() % (out.size() + 1));
            out.insert(pos, 1, alphabet[rng() % (sizeof(alphabet) - 1)]);
        }
        else if (choice == 2 && !out.empty())
        {
            // Delete byte.
            const auto pos = static_cast<std::size_t>(rng() % out.size());
            out.erase(pos, 1);
        }
        else if (choice == 3 && out.size() < 4096)
        {
            // Duplicate a slice.
            const auto start = out.empty() ? 0 : static_cast<std::size_t>(rng() % out.size());
            const auto len = std::min<std::size_t>(16, out.size() - start);
            out.insert(start, out.substr(start, len));
        }
        else if (!out.empty())
        {
            // Truncate.
            out.resize(static_cast<std::size_t>(rng() % out.size()));
        }
    }
    return out;
}

}

int main()
{
    try
    {
        HttpParserLimits limits;
        limits.max_request_line_bytes = 256;
        limits.max_header_bytes = 1024;
        limits.max_body_bytes = 2048;
        limits.max_header_count = 32;
        limits.max_chunk_line_bytes = 64;
        limits.max_chunk_metadata_bytes = 256;

        const auto seeds = seed_corpus();
        for (const auto& seed : seeds)
        {
            run_single_and_fragmented(seed, limits, seed.size());
            run_single_and_fragmented(seed, limits, 1);
            run_single_and_fragmented(seed, limits, 7);
        }

        // Fixed seed for reproducible regression runs.
        std::mt19937_64 rng(0x5EED2026ULL);
        constexpr std::size_t iterations = 4000;
        for (std::size_t i = 0; i < iterations; ++i)
        {
            const auto& base = seeds[static_cast<std::size_t>(rng() % seeds.size())];
            const auto mutated = mutate(base, rng);
            const auto chunk = static_cast<std::size_t>(1 + (rng() % 19));
            run_single_and_fragmented(mutated, limits, mutated.size());
            run_single_and_fragmented(mutated, limits, chunk);
        }

        // Verify explicit request-line limit enforcement.
        {
            HttpParser parser(limits);
            const std::string huge_target(limits.max_request_line_bytes + 32, 'a');
            const std::string req = "GET /" + huge_target + " HTTP/1.1\r\nHost: localhost\r\n\r\n";
            const auto result = parser.feed(req);
            require(result.status == HttpParseStatus::Error,
                "oversized request line must fail parsing");
        }
    }
    catch (const std::exception& exception)
    {
        std::cerr << "[fail] " << exception.what() << '\n';
        return 1;
    }

    std::cout << "Deterministic HTTP parser fuzzing harness passed (4000+ mutations).\n";
    return 0;
}
