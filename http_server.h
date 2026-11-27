#pragma once
// A small HTTP/1.1 server that listens on 127.0.0.1 ONLY (never on the network). It does the socket work
// and the strict parsing, then hands a clean HttpRequest to a handler (ApiService::handle).
//
// Deliberately minimal: GET-style requests, no bodies, no keep-alive, no TLS (traffic never leaves the PC).
// Limits: header size, read/write time and the number of simultaneous connections are all capped.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

#include "http_types.h"

class HttpServer {
public:
    using Handler = std::function<HttpResponse(const HttpRequest&)>;

    struct Options {
        int port = 8787;                       // 0 = let the operating system pick a free port
        std::size_t maxHeaderBytes = 8192;     // bigger requests are refused (431)
        std::size_t maxBodyBytes = 65536;      // POST JSON bodies larger than 64 KB are refused (413)
        int ioTimeoutMs = 5000;                // a client that stays silent this long is dropped (408)
        int maxConnections = 24;               // more at the same time get "503 busy"
    };

    HttpServer(Handler handler, Options options);
    ~HttpServer();
    HttpServer(const HttpServer&) = delete;
    HttpServer& operator=(const HttpServer&) = delete;

    bool listen(std::string& error);           // binds 127.0.0.1; false + a readable message if the port is taken
    int port() const { return port_; }         // the real port (useful when 0 was requested)
    void startAccepting();                     // call after listen()
    void stop();                               // idempotent; waits for running requests to finish

    // For tests: connects to 127.0.0.1:port, sends `bytes` as they are and returns everything the server
    // answers until it closes the connection. `address` lets a test try another local address (e.g. 127.0.0.2).
    static std::string rawRequest(int port, const std::string& bytes, int timeoutMs = 3000,
                                  const std::string& address = "127.0.0.1");

private:
    void acceptLoop();
    void serve(std::uintptr_t clientSocket);

    Handler handler_;
    Options options_;
    int port_ = 0;
    std::uintptr_t listenSocket_;
    bool winsockStarted_ = false;
    std::atomic<bool> running_{false};
    std::atomic<int> active_{0};
    std::thread acceptThread_;
};
