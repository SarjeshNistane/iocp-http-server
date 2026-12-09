#pragma once

#include "http_server/http_parser.hpp"

#include <functional>
#include <map>
#include <string>
#include <string_view>

namespace http_server
{

struct RouteResponse
{
    std::string body;
    std::string content_type{"text/plain; charset=utf-8"};
    // When set, serialized as a Cache-Control response header. The dashboard
    // assets use "no-cache" so a rebuilt page is never stranded in a
    // heuristic browser cache (this server sends no validators).
    std::string cache_control{};
    // When set, serialized as an Allow response header (405 responses).
    std::string allow{};
};

class Router
{
public:
    using Handler = std::function<RouteResponse(const HttpRequest&)>;

    void add_route(HttpMethod method, std::string target, Handler handler);
    std::string handle(const HttpRequest& request) const;

private:
    std::map<std::pair<HttpMethod, std::string>, Handler> routes_;
};

}
