#pragma once
// Plain request / response data for the local HTTP API. No sockets and no OS code here,
// so the API logic can be tested by simply building a HttpRequest by hand.

#include <map>
#include <string>
#include <utility>
#include <vector>

struct HttpRequest {
    std::string method;                              // "GET" or "POST"
    std::string path;                                // decoded, no query string: "/api/live"
    std::map<std::string, std::string> query;        // decoded: {"limit": "10"}
    std::map<std::string, std::string> headers;      // header names in lower case: {"host": "127.0.0.1:8787"}
    std::string body;                                // request body (for POST, capped by HttpServer)

    const std::string* header(const std::string& lowerName) const {
        auto it = headers.find(lowerName);
        return it == headers.end() ? nullptr : &it->second;
    }
};

struct HttpResponse {
    int status = 200;
    std::string contentType = "application/json; charset=utf-8";
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;   // extra headers
};
