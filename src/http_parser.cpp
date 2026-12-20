#include "http_server/http_parser.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <stdexcept>
#include <utility>

namespace http_server
{
namespace
{

char ascii_lower(char value)
{
    if (value >= 'A' && value <= 'Z')
    {
        return static_cast<char>(value - 'A' + 'a');
    }
    return value;
}

bool is_token_character(char value)
{
    return (value >= '0' && value <= '9')
        || (value >= 'A' && value <= 'Z')
        || (value >= 'a' && value <= 'z')
        || value == '!' || value == '#' || value == '$' || value == '%'
        || value == '&' || value == '\'' || value == '*'
        || value == '+' || value == '-' || value == '.' || value == '^'
        || value == '_' || value == '`' || value == '|' || value == '~';
}

bool is_token(std::string_view value)
{
    return !value.empty()
        && std::all_of(value.begin(), value.end(), is_token_character);
}

bool is_hex_digit(char value)
{
    return (value >= '0' && value <= '9')
        || (value >= 'A' && value <= 'F')
        || (value >= 'a' && value <= 'f');
}

bool parse_ipv6_side(std::string_view side, bool allow_ipv4, std::size_t& groups)
{
    if (side.empty())
    {
        return true;
    }

    std::size_t position = 0;
    while (position < side.size())
    {
        const auto colon = side.find(':', position);
        const auto end = colon == std::string_view::npos ? side.size() : colon;
        const auto group = side.substr(position, end - position);
        if (group.empty())
        {
            return false;
        }

        if (group.find('.') != std::string_view::npos)
        {
            if (!allow_ipv4 || colon != std::string_view::npos)
            {
                return false;
            }
            std::size_t octet_position = 0;
            for (int octet = 0; octet < 4; ++octet)
            {
                const auto dot = group.find('.', octet_position);
                const auto octet_end = dot == std::string_view::npos ? group.size() : dot;
                const auto digits = group.substr(octet_position, octet_end - octet_position);
                if (digits.empty() || digits.size() > 3
                    || !std::all_of(digits.begin(), digits.end(), [](char digit)
                    {
                        return digit >= '0' && digit <= '9';
                    }))
                {
                    return false;
                }
                unsigned int value = 0;
                for (const char digit : digits)
                {
                    value = value * 10 + static_cast<unsigned int>(digit - '0');
                }
                if (value > 255 || (octet < 3) != (dot != std::string_view::npos))
                {
                    return false;
                }
                if (dot != std::string_view::npos)
                {
                    octet_position = dot + 1;
                }
            }
            groups += 2;
        }
        else
        {
            if (group.size() > 4
                || !std::all_of(group.begin(), group.end(), is_hex_digit))
            {
                return false;
            }
            ++groups;
        }

        if (colon == std::string_view::npos)
        {
            break;
        }
        position = colon + 1;
        if (position == side.size())
        {
            return false;
        }
    }
    return true;
}

bool is_valid_ipv6_address(std::string_view address)
{
    const auto compression = address.find("::");
    if (compression == std::string_view::npos)
    {
        std::size_t groups = 0;
        return parse_ipv6_side(address, true, groups) && groups == 8;
    }
    if (address.find("::", compression + 2) != std::string_view::npos)
    {
        return false;
    }

    const auto left = address.substr(0, compression);
    const auto right = address.substr(compression + 2);
    if (left.find('.') != std::string_view::npos)
    {
        return false;
    }
    std::size_t groups = 0;
    return parse_ipv6_side(left, false, groups)
        && parse_ipv6_side(right, true, groups)
        && groups < 8;
}

bool is_valid_authority(std::string_view authority)
{
    if (authority.empty() || authority.find(',') != std::string_view::npos)
    {
        return false;
    }

    std::string_view host;
    std::string_view port;
    bool has_port = false;
    if (authority.front() == '[')
    {
        const auto closing_bracket = authority.find(']');
        if (closing_bracket == std::string_view::npos
            || !is_valid_ipv6_address(authority.substr(1, closing_bracket - 1)))
        {
            return false;
        }
        const auto suffix = authority.substr(closing_bracket + 1);
        if (suffix.empty())
        {
            return true;
        }
        if (suffix.front() != ':')
        {
            return false;
        }
        has_port = true;
        port = suffix.substr(1);
    }
    else
    {
        const auto colon = authority.find(':');
        if (colon != std::string_view::npos)
        {
            if (authority.find(':', colon + 1) != std::string_view::npos)
            {
                return false;
            }
            has_port = true;
            host = authority.substr(0, colon);
            port = authority.substr(colon + 1);
        }
        else
        {
            host = authority;
        }

        if (host.empty())
        {
            return false;
        }
        for (std::size_t index = 0; index < host.size(); ++index)
        {
            const auto byte = static_cast<unsigned char>(host[index]);
            const bool valid_reg_name_character =
                (byte >= 'A' && byte <= 'Z')
                || (byte >= 'a' && byte <= 'z')
                || (byte >= '0' && byte <= '9')
                || byte == '-' || byte == '.' || byte == '_' || byte == '~'
                || byte == '!' || byte == '$' || byte == '&' || byte == '\''
                || byte == '(' || byte == ')' || byte == '*'
                || byte == '+' || byte == ',' || byte == ';' || byte == '=';
            if (valid_reg_name_character)
            {
                continue;
            }
            if (host[index] == '%' && index + 2 < host.size()
                && is_hex_digit(host[index + 1]) && is_hex_digit(host[index + 2]))
            {
                index += 2;
                continue;
            }
            return false;
        }
    }

    return !has_port || (!port.empty()
        && std::all_of(port.begin(), port.end(), [](char digit)
        {
            return digit >= '0' && digit <= '9';
        }));
}

std::string lowercase(std::string_view value)
{
    std::string result;
    result.reserve(value.size());
    for (const char character : value)
    {
        result.push_back(ascii_lower(character));
    }
    return result;
}

std::string_view trim_ows(std::string_view value)
{
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
    {
        value.remove_prefix(1);
    }
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
    {
        value.remove_suffix(1);
    }
    return value;
}

bool parse_token_list(std::string_view value, std::vector<std::string>& tokens)
{
    tokens.clear();
    std::size_t position = 0;
    while (position < value.size())
    {
        const auto comma = value.find(',', position);
        const auto end = comma == std::string_view::npos ? value.size() : comma;
        const auto token = trim_ows(value.substr(position, end - position));
        if (!is_token(token))
        {
            return false;
        }
        tokens.push_back(lowercase(token));
        if (comma == std::string_view::npos)
        {
            return true;
        }
        position = comma + 1;
    }
    return false;
}

bool is_valid_version(std::string_view version)
{
    constexpr std::string_view prefix{"HTTP/"};
    if (version.substr(0, prefix.size()) != prefix)
    {
        return false;
    }

    const auto version_number = version.substr(prefix.size());
    const auto dot = version_number.find('.');
    if (dot == std::string_view::npos || dot == 0 || dot + 1 == version_number.size())
    {
        return false;
    }

    const auto is_digit = [](char value) { return value >= '0' && value <= '9'; };
    return std::all_of(version_number.begin(), version_number.begin() + dot, is_digit)
        && std::all_of(version_number.begin() + dot + 1, version_number.end(), is_digit);
}

bool is_valid_origin_form(std::string_view target)
{
    if (target.empty() || target.front() != '/')
    {
        return false;
    }

    const auto query_start = target.find('?');
    const auto path = target.substr(0, query_start);
    const auto query = query_start == std::string_view::npos
        ? std::string_view{}
        : target.substr(query_start + 1);
    const auto is_unreserved = [](unsigned char byte)
    {
        return (byte >= 'A' && byte <= 'Z')
            || (byte >= 'a' && byte <= 'z')
            || (byte >= '0' && byte <= '9')
            || byte == '-' || byte == '.' || byte == '_' || byte == '~';
    };
    const auto is_sub_delimiter = [](unsigned char byte)
    {
        return byte == '!' || byte == '$' || byte == '&' || byte == '\''
            || byte == '(' || byte == ')' || byte == '*'
            || byte == '+' || byte == ',' || byte == ';' || byte == '=';
    };
    const auto is_valid_component = [&](std::string_view component, bool in_query)
    {
        for (std::size_t index = 0; index < component.size(); ++index)
        {
            const auto byte = static_cast<unsigned char>(component[index]);
            if (is_unreserved(byte) || is_sub_delimiter(byte)
                || byte == ':' || byte == '@' || (in_query && byte == '/'))
            {
                continue;
            }
            if (in_query && byte == '?')
            {
                continue;
            }
            if (!in_query && byte == '/')
            {
                continue;
            }
            if (byte == '%' && index + 2 < component.size()
                && is_hex_digit(component[index + 1]) && is_hex_digit(component[index + 2]))
            {
                index += 2;
                continue;
            }
            return false;
        }
        return true;
    };

    return is_valid_component(path, false) && is_valid_component(query, true);
}

bool is_valid_chunk_extensions(std::string_view extensions)
{
    std::size_t position = 0;
    const auto skip_bws = [&]()
    {
        while (position < extensions.size()
            && (extensions[position] == ' ' || extensions[position] == '\t'))
        {
            ++position;
        }
    };
    while (position < extensions.size())
    {
        skip_bws();
        if (position >= extensions.size())
        {
            break;
        }
        if (extensions[position] != ';')
        {
            return false;
        }
        ++position;
        skip_bws();

        const auto name_start = position;
        while (position < extensions.size() && is_token_character(extensions[position]))
        {
            ++position;
        }
        if (position == name_start)
        {
            return false;
        }

        skip_bws();
        if (position < extensions.size() && extensions[position] == '=')
        {
            ++position;
            skip_bws();
            if (position == extensions.size())
            {
                return false;
            }

            if (extensions[position] == '"')
            {
                ++position;
                bool closed = false;
                while (position < extensions.size())
                {
                    const auto byte = static_cast<unsigned char>(extensions[position]);
                    if (extensions[position] == '"')
                    {
                        ++position;
                        closed = true;
                        break;
                    }
                    if (extensions[position] == '\\')
                    {
                        ++position;
                        if (position == extensions.size())
                        {
                            return false;
                        }
                        const auto escaped = static_cast<unsigned char>(extensions[position]);
                        if (!(escaped == '\t' || (escaped >= 0x20 && escaped <= 0x7e)))
                        {
                            return false;
                        }
                        ++position;
                        continue;
                    }
                    if (!(byte == '\t' || byte == ' ' || byte == '!'
                        || (byte >= '#' && byte <= '[')
                        || (byte >= ']' && byte <= '~')))
                    {
                        return false;
                    }
                    ++position;
                }
                if (!closed)
                {
                    return false;
                }
            }
            else
            {
                const auto value_start = position;
                while (position < extensions.size()
                    && is_token_character(extensions[position]))
                {
                    ++position;
                }
                if (position == value_start)
                {
                    return false;
                }
            }
        }

        skip_bws();
        if (position < extensions.size() && extensions[position] != ';')
        {
            return false;
        }
    }
    return true;
}

}

HttpParser::HttpParser(HttpParserLimits limits)
    : limits_(limits)
{
    if (limits_.max_request_line_bytes == 0
        || limits_.max_header_bytes == 0
        || limits_.max_header_count == 0
        || limits_.max_chunk_line_bytes == 0
        || limits_.max_chunk_metadata_bytes == 0)
    {
        throw std::invalid_argument("HTTP parser limits must be non-zero, except max_body_bytes.");
    }
}

HttpParseResult HttpParser::feed(std::string_view bytes)
{
    HttpParseResult result;
    if (error_)
    {
        result.status = HttpParseStatus::Error;
        result.error = error_;
        return result;
    }

    std::size_t position = 0;
    while (position < bytes.size())
    {
        if (state_ == State::FixedBody || state_ == State::ChunkData)
        {
            const auto count = std::min(remaining_bytes_, bytes.size() - position);
            current_.body.append(bytes.data() + position, count);
            remaining_bytes_ -= count;
            position += count;
            if (remaining_bytes_ == 0)
            {
                if (state_ == State::FixedBody)
                {
                    complete_request(result);
                }
                else
                {
                    state_ = State::ChunkDataTerminator;
                    chunk_terminator_position_ = 0;
                }
            }
            continue;
        }

        if (state_ == State::ChunkDataTerminator)
        {
            if (chunk_metadata_bytes_ == limits_.max_chunk_metadata_bytes)
            {
                fail(HttpStatusCode::PayloadTooLarge);
                break;
            }
            ++chunk_metadata_bytes_;
            const char expected = chunk_terminator_position_ == 0 ? '\r' : '\n';
            if (bytes[position] != expected)
            {
                fail(HttpStatusCode::BadRequest);
                break;
            }
            ++position;
            ++chunk_terminator_position_;
            if (chunk_terminator_position_ == 2)
            {
                state_ = State::ChunkSize;
                chunk_terminator_position_ = 0;
            }
            continue;
        }

        if (state_ == State::Error)
        {
            break;
        }

        if (state_ == State::RequestLine || state_ == State::Headers || state_ == State::Trailers)
        {
            if (header_bytes_ == limits_.max_header_bytes)
            {
                fail(HttpStatusCode::HeaderFieldsTooLarge);
                break;
            }
            ++header_bytes_;
        }
        else if (state_ == State::ChunkSize)
        {
            if (chunk_metadata_bytes_ == limits_.max_chunk_metadata_bytes)
            {
                fail(HttpStatusCode::PayloadTooLarge);
                break;
            }
            ++chunk_metadata_bytes_;
        }

        consume_line_byte(bytes[position], result);
        ++position;
        if (error_)
        {
            break;
        }
    }

    if (error_)
    {
        result.status = HttpParseStatus::Error;
        result.error = error_;
    }
    else if (!result.requests.empty())
    {
        result.status = HttpParseStatus::Complete;
    }
    return result;
}

HttpParseResult HttpParser::finish()
{
    HttpParseResult result;
    if (error_)
    {
        result.status = HttpParseStatus::Error;
        result.error = error_;
        return result;
    }

    if (state_ != State::RequestLine || !line_.empty() || saw_carriage_return_ || header_bytes_ != 0)
    {
        fail(HttpStatusCode::BadRequest);
        result.status = HttpParseStatus::Error;
        result.error = error_;
    }
    return result;
}

void HttpParser::reset()
{
    error_.reset();
    reset_request();
}

bool HttpParser::is_in_request() const noexcept
{
    return state_ != State::RequestLine || !line_.empty() || saw_carriage_return_ || header_bytes_ != 0;
}

bool HttpParser::is_reading_body() const noexcept
{
    return state_ == State::FixedBody
        || state_ == State::ChunkSize
        || state_ == State::ChunkData
        || state_ == State::ChunkDataTerminator
        || state_ == State::Trailers;
}

void HttpParser::consume_line_byte(char byte, HttpParseResult& result)
{
    if (saw_carriage_return_)
    {
        if (byte != '\n')
        {
            fail(HttpStatusCode::BadRequest);
            return;
        }
        saw_carriage_return_ = false;
        const auto completed_line = std::move(line_);
        line_.clear();
        process_line(completed_line, result);
        return;
    }

    if (byte == '\r')
    {
        saw_carriage_return_ = true;
        return;
    }
    if (byte == '\n')
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }

    line_.push_back(byte);
    if (state_ == State::RequestLine && line_.size() > limits_.max_request_line_bytes)
    {
        fail(HttpStatusCode::HeaderFieldsTooLarge);
    }
    else if (state_ == State::ChunkSize && line_.size() > limits_.max_chunk_line_bytes)
    {
        fail(HttpStatusCode::BadRequest);
    }
}

void HttpParser::process_line(std::string_view line, HttpParseResult& result)
{
    switch (state_)
    {
    case State::RequestLine:
        process_request_line(line);
        break;
    case State::Headers:
        if (line.empty())
        {
            finish_headers(result);
        }
        else
        {
            process_header_line(line, false);
        }
        break;
    case State::ChunkSize:
        process_chunk_size(line);
        break;
    case State::Trailers:
        if (line.empty())
        {
            complete_request(result);
        }
        else
        {
            process_header_line(line, true);
        }
        break;
    case State::FixedBody:
    case State::ChunkData:
    case State::ChunkDataTerminator:
    case State::Error:
        fail(HttpStatusCode::BadRequest);
        break;
    }
}

void HttpParser::process_request_line(std::string_view line)
{
    if (line.empty())
    {
        // RFC 9112 §4: ignore at least one leading empty line. The header
        // byte counter in feed() bounds how many can be skipped.
        return;
    }
    const auto first_space = line.find(' ');
    if (first_space == std::string_view::npos || first_space == 0)
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }
    const auto second_space = line.find(' ', first_space + 1);
    if (second_space == std::string_view::npos
        || second_space == first_space + 1
        || second_space + 1 == line.size()
        || line.find(' ', second_space + 1) != std::string_view::npos)
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }

    const auto method = line.substr(0, first_space);
    const auto target = line.substr(first_space + 1, second_space - first_space - 1);
    const auto version = line.substr(second_space + 1);
    if (!is_token(method))
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }

    if (method == "GET")
    {
        current_.method = HttpMethod::Get;
    }
    else if (method == "HEAD")
    {
        current_.method = HttpMethod::Head;
    }
    else if (method == "POST")
    {
        current_.method = HttpMethod::Post;
    }
    else
    {
        fail(HttpStatusCode::NotImplemented);
        return;
    }

    if (!is_valid_origin_form(target))
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }
    if (!is_valid_version(version))
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }
    if (version != "HTTP/1.1")
    {
        fail(HttpStatusCode::HttpVersionNotSupported);
        return;
    }

    current_.target.assign(target);
    state_ = State::Headers;
}

void HttpParser::process_header_line(std::string_view line, bool trailer)
{
    if (line.front() == ' ' || line.front() == '\t')
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }
    const auto colon = line.find(':');
    if (colon == std::string_view::npos || colon == 0)
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }

    const auto name = line.substr(0, colon);
    if (!is_token(name))
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }

    auto value = line.substr(colon + 1);
    for (const auto byte : value)
    {
        const auto character = static_cast<unsigned char>(byte);
        if (!(character == '\t' || (character >= 0x20 && character <= 0x7e)))
        {
            fail(HttpStatusCode::BadRequest);
            return;
        }
    }
    value = trim_ows(value);
    const auto normalized_name = lowercase(name);

    if (header_count_ == limits_.max_header_count)
    {
        fail(HttpStatusCode::HeaderFieldsTooLarge);
        return;
    }
    ++header_count_;

    if (trailer)
    {
        if (normalized_name == "content-length"
            || normalized_name == "transfer-encoding"
            || normalized_name == "host"
            || normalized_name == "connection"
            || normalized_name == "trailer"
            || normalized_name == "upgrade"
            || normalized_name == "expect"
            || normalized_name == "content-type"
            || normalized_name == "content-encoding"
            || normalized_name == "content-range"
            || normalized_name == "content-language"
            || normalized_name == "authorization"
            || normalized_name == "if-match"
            || normalized_name == "if-none-match"
            || normalized_name == "if-modified-since"
            || normalized_name == "if-unmodified-since"
            || normalized_name == "if-range")
        {
            fail(HttpStatusCode::BadRequest);
            return;
        }
        current_.headers.push_back({normalized_name, std::string(value)});
        return;
    }

    if (normalized_name == "host")
    {
        if (host_seen_ || !is_valid_authority(value))
        {
            fail(HttpStatusCode::BadRequest);
            return;
        }
        host_seen_ = true;
    }
    else if (normalized_name == "content-length")
    {
        if (content_length_seen_ || value.empty())
        {
            fail(HttpStatusCode::BadRequest);
            return;
        }
        content_length_seen_ = true;
        std::size_t parsed_length = 0;
        const auto conversion = std::from_chars(
            value.data(), value.data() + value.size(), parsed_length);
        if (conversion.ec == std::errc::result_out_of_range)
        {
            fail(HttpStatusCode::PayloadTooLarge);
            return;
        }
        if (conversion.ec != std::errc{} || conversion.ptr != value.data() + value.size())
        {
            fail(HttpStatusCode::BadRequest);
            return;
        }
        if (parsed_length > limits_.max_body_bytes)
        {
            fail(HttpStatusCode::PayloadTooLarge);
            return;
        }
        content_length_ = parsed_length;
    }
    else if (normalized_name == "transfer-encoding")
    {
        if (transfer_encoding_seen_)
        {
            fail(HttpStatusCode::BadRequest);
            return;
        }
        transfer_encoding_seen_ = true;
        if (!parse_token_list(value, transfer_codings_))
        {
            fail(HttpStatusCode::BadRequest);
            return;
        }
    }
    else if (normalized_name == "connection")
    {
        std::vector<std::string> tokens;
        if (!parse_token_list(value, tokens))
        {
            fail(HttpStatusCode::BadRequest);
            return;
        }
        for (const auto& token : tokens)
        {
            if (token == "close")
            {
                current_.keep_alive = false;
            }
            else if (token == "upgrade")
            {
                upgrade_seen_ = true;
            }
        }
    }
    else if (normalized_name == "expect")
    {
        expectation_seen_ = true;
    }
    else if (normalized_name == "upgrade")
    {
        upgrade_seen_ = true;
    }

    current_.headers.push_back({normalized_name, std::string(value)});
}

void HttpParser::finish_headers(HttpParseResult& result)
{
    if (!host_seen_)
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }
    // Framing conflicts are 400s and must not be masked by Expect/Upgrade.
    if (content_length_seen_ && transfer_encoding_seen_)
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }
    if (expectation_seen_)
    {
        fail(HttpStatusCode::ExpectationFailed);
        return;
    }
    if (upgrade_seen_)
    {
        fail(HttpStatusCode::NotImplemented);
        return;
    }

    if (transfer_encoding_seen_)
    {
        const auto chunked_count = static_cast<std::size_t>(
            std::count(transfer_codings_.begin(), transfer_codings_.end(), "chunked"));
        if (chunked_count > 1
            || (chunked_count == 1 && transfer_codings_.back() != "chunked"))
        {
            fail(HttpStatusCode::BadRequest);
            return;
        }
        if (chunked_count != 1 || transfer_codings_.size() != 1)
        {
            fail(HttpStatusCode::NotImplemented);
            return;
        }
        state_ = State::ChunkSize;
        return;
    }

    if (content_length_)
    {
        remaining_bytes_ = *content_length_;
        if (remaining_bytes_ != 0)
        {
            current_.body.reserve(remaining_bytes_);
            state_ = State::FixedBody;
            return;
        }
    }
    complete_request(result);
}

void HttpParser::process_chunk_size(std::string_view line)
{
    const auto extension_start = line.find(';');
    auto size_text = line.substr(0, extension_start);
    while (!size_text.empty()
        && (size_text.back() == ' ' || size_text.back() == '\t'))
    {
        size_text.remove_suffix(1); // BWS before extension or CRLF
    }
    if (size_text.empty())
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }

    std::size_t chunk_size = 0;
    for (const char digit : size_text)
    {
        std::size_t value = 0;
        if (digit >= '0' && digit <= '9')
        {
            value = static_cast<std::size_t>(digit - '0');
        }
        else if (digit >= 'a' && digit <= 'f')
        {
            value = static_cast<std::size_t>(digit - 'a' + 10);
        }
        else if (digit >= 'A' && digit <= 'F')
        {
            value = static_cast<std::size_t>(digit - 'A' + 10);
        }
        else
        {
            fail(HttpStatusCode::BadRequest);
            return;
        }

        if (chunk_size > (std::numeric_limits<std::size_t>::max() - value) / 16)
        {
            fail(HttpStatusCode::PayloadTooLarge);
            return;
        }
        chunk_size = chunk_size * 16 + value;
    }

    if (extension_start != std::string_view::npos
        && !is_valid_chunk_extensions(line.substr(extension_start)))
    {
        fail(HttpStatusCode::BadRequest);
        return;
    }
    // Valid chunk extensions are ignored (RFC 9112 §7.1.1), then the usual
    // body-limit and zero-chunk handling below applies.

    if (chunk_size > limits_.max_body_bytes - current_.body.size())
    {
        fail(HttpStatusCode::PayloadTooLarge);
        return;
    }
    if (chunk_size == 0)
    {
        state_ = State::Trailers;
        return;
    }

    current_.body.reserve(current_.body.size() + chunk_size);
    remaining_bytes_ = chunk_size;
    state_ = State::ChunkData;
}

void HttpParser::complete_request(HttpParseResult& result)
{
    result.requests.push_back(std::move(current_));
    reset_request();
}

void HttpParser::fail(HttpStatusCode status)
{
    error_ = status;
    state_ = State::Error;
}

void HttpParser::reset_request()
{
    state_ = State::RequestLine;
    current_ = HttpRequest{};
    line_.clear();
    header_bytes_ = 0;
    header_count_ = 0;
    remaining_bytes_ = 0;
    chunk_metadata_bytes_ = 0;
    chunk_terminator_position_ = 0;
    saw_carriage_return_ = false;
    host_seen_ = false;
    content_length_seen_ = false;
    transfer_encoding_seen_ = false;
    expectation_seen_ = false;
    upgrade_seen_ = false;
    content_length_.reset();
    transfer_codings_.clear();
}

}
