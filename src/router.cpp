#include "http_server/router.hpp"

#include <stdexcept>
#include <utility>

namespace http_server
{

void Router::add_route(HttpMethod method, std::string target, Handler handler)
{
    if (target.empty() || target.front() != '/' || !handler)
    {
        throw std::invalid_argument("Routes require an origin-form target and handler.");
    }

    const bool inserted = routes_.emplace(
        std::make_pair(method, std::move(target)),
        std::move(handler)).second;
    if (!inserted)
    {
        throw std::invalid_argument("A route for this method and target already exists.");
    }
}

std::string Router::handle(const HttpRequest& request) const
{
    // Route on the path portion only: "/health?x=1" must match "/health".
    std::string_view path = request.target;
    if (const auto query_start = path.find('?'); query_start != std::string_view::npos)
    {
        path = path.substr(0, query_start);
    }

    auto route = routes_.find(std::make_pair(request.method, std::string(path)));
    if (route == routes_.end() && request.method == HttpMethod::Head)
    {
        route = routes_.find(std::make_pair(HttpMethod::Get, std::string(path)));
    }

    const bool found = route != routes_.end();
    RouteResponse response;
    unsigned int status = 404;
    std::string_view reason = "Not Found";
    if (found)
    {
        response = route->second(request);
        status = 200;
        reason = "OK";
    }
    else
    {
        // Known path, wrong method: 405 with Allow (HEAD counts via GET fallback).
        std::string allow;
        bool has_get = false;
        for (const auto& [key, handler] : routes_)
        {
            static_cast<void>(handler);
            if (key.second != path)
            {
                continue;
            }
            if (key.first == HttpMethod::Get)
            {
                has_get = true;
            }
            if (!allow.empty())
            {
                allow += ", ";
            }
            allow += key.first == HttpMethod::Get ? "GET"
                : key.first == HttpMethod::Head ? "HEAD" : "POST";
        }
        if (!allow.empty())
        {
            if (has_get && allow.find("HEAD") == std::string::npos)
            {
                allow += ", HEAD";
            }
            response = RouteResponse{
                "Method Not Allowed\n",
                "text/plain; charset=utf-8",
                "",
                allow};
            status = 405;
            reason = "Method Not Allowed";
        }
        else
        {
            response = RouteResponse{"Not Found\n", "text/plain; charset=utf-8"};
        }
    }
    const auto content_length = response.body.size();

    std::string serialized = "HTTP/1.1 " + std::to_string(status) + " "
        + std::string(reason) + "\r\nContent-Type: " + response.content_type
        + "\r\nContent-Length: " + std::to_string(content_length)
        + "\r\nConnection: " + (request.keep_alive ? "keep-alive" : "close");
    if (!response.allow.empty())
    {
        serialized += "\r\nAllow: " + response.allow;
    }
    if (!response.cache_control.empty())
    {
        serialized += "\r\nCache-Control: " + response.cache_control;
    }
    serialized += "\r\n\r\n";
    if (request.method != HttpMethod::Head)
    {
        serialized += response.body;
    }
    return serialized;
}

}
