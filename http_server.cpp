#include "http_server.h"

#include <chrono>
#include <cstring>
#include <exception>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
using sock_t = SOCKET;
static const sock_t kBadSocket = INVALID_SOCKET;
static void closeSock(sock_t s) { ::closesocket(s); }
static bool wasTimeout() { return WSAGetLastError() == WSAETIMEDOUT; }
static void setTimeouts(sock_t s, int ms) {
    const DWORD t = static_cast<DWORD>(ms);
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&t), sizeof(t));
}
static const int kSelectNfdsOffset = 0;   // ignored by Winsock
#else
#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
using sock_t = int;
static const sock_t kBadSocket = -1;
static void closeSock(sock_t s) { ::close(s); }
static bool wasTimeout() { return errno == EAGAIN || errno == EWOULDBLOCK; }
static void setTimeouts(sock_t s, int ms) {
    timeval tv{};
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}
static const int kSelectNfdsOffset = 1;
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#endif

#ifdef _WIN32
#define SEND_FLAGS 0
#else
#define SEND_FLAGS MSG_NOSIGNAL   // a client that vanished must not kill the whole program with SIGPIPE
#endif

namespace {

const std::uintptr_t kNoSocket = static_cast<std::uintptr_t>(-1);

const char* reasonPhrase(int status) {
    switch (status) {
        case 200: return "OK";
        case 400: return "Bad Request";
        case 401: return "Unauthorized";
        case 403: return "Forbidden";
        case 404: return "Not Found";
        case 405: return "Method Not Allowed";
        case 408: return "Request Timeout";
        case 413: return "Payload Too Large";
        case 415: return "Unsupported Media Type";
        case 429: return "Too Many Requests";
        case 431: return "Request Header Fields Too Large";
        case 503: return "Service Unavailable";
        default: return status >= 500 ? "Internal Server Error" : "Error";
    }
}

std::string simpleError(int status, const char* code, const char* message) {
    HttpResponse r;
    r.status = status;
    r.body = std::string("{\"schemaVersion\":1,\"error\":{\"code\":\"") + code + "\",\"message\":\"" + message + "\"}}";
    std::string out = std::string("HTTP/1.1 ") + std::to_string(status) + " " + reasonPhrase(status) + "\r\n" +
                      "Content-Type: application/json; charset=utf-8\r\nCache-Control: no-store\r\n"
                      "X-Content-Type-Options: nosniff\r\nContent-Length: " + std::to_string(r.body.size()) +
                      "\r\nConnection: close\r\n\r\n" + r.body;
    return out;
}

std::string serialize(const HttpResponse& r) {
    std::string out = "HTTP/1.1 " + std::to_string(r.status) + " " + reasonPhrase(r.status) + "\r\n";
    out += "Content-Type: " + r.contentType + "\r\n";
    out += "Content-Length: " + std::to_string(r.body.size()) + "\r\n";
    out += "Connection: close\r\n";
    for (const auto& h : r.headers) out += h.first + ": " + h.second + "\r\n";
    out += "\r\n";
    out += r.body;
    return out;
}

bool sendAll(sock_t s, const std::string& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
        const int n = static_cast<int>(::send(s, data.data() + sent, static_cast<int>(data.size() - sent), SEND_FLAGS));
        if (n <= 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// %XX decoding. Rejects broken escapes and an encoded NUL (%00), a classic trick to hide the end of a string.
bool percentDecode(const std::string& in, bool plusIsSpace, std::string& out) {
    out.clear();
    out.reserve(in.size());
    for (std::size_t i = 0; i < in.size(); ++i) {
        const char c = in[i];
        if (c == '%') {
            if (i + 2 >= in.size()) return false;   // "%" must be followed by two characters
            const int hi = hexValue(in[i + 1]);
            const int lo = hexValue(in[i + 2]);
            if (hi < 0 || lo < 0) return false;
            const int v = hi * 16 + lo;
            if (v == 0) return false;
            out.push_back(static_cast<char>(v));
            i += 2;
        } else if (c == '+' && plusIsSpace) {
            out.push_back(' ');
        } else {
            out.push_back(c);
        }
    }
    return true;
}

bool hasControlChars(const std::string& s, bool allowTab) {
    for (unsigned char c : s) {
        if (c < 0x20 && !(allowTab && c == '\t')) return true;
        if (c == 0x7F) return true;
    }
    return false;
}

std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) --b;
    return s.substr(a, b - a);
}

// Returns 0 when the request is fine, otherwise the HTTP status to answer with. `why` is a fixed, JSON-safe text.
int parseRequestHead(const std::string& head, std::size_t maxBodyBytes, HttpRequest& req,
                     std::size_t& contentLengthOut, const char*& why) {
    contentLengthOut = 0;
    std::size_t lineEnd = head.find("\r\n");
    const std::string first = head.substr(0, lineEnd);
    if (hasControlChars(first, false)) { why = "Control characters in the request line."; return 400; }

    const std::size_t sp1 = first.find(' ');
    const std::size_t sp2 = sp1 == std::string::npos ? std::string::npos : first.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) { why = "Malformed request line."; return 400; }
    req.method = first.substr(0, sp1);
    const std::string target = first.substr(sp1 + 1, sp2 - sp1 - 1);
    const std::string version = first.substr(sp2 + 1);

    if (req.method.empty() || req.method.size() > 16) { why = "Malformed method."; return 400; }
    for (char c : req.method) if (c < 'A' || c > 'Z') { why = "Malformed method."; return 400; }
    if (version != "HTTP/1.1" && version != "HTTP/1.0") { why = "Only HTTP/1.0 and HTTP/1.1 are supported."; return 400; }
    if (target.empty() || target[0] != '/' || target.size() > 2048) { why = "Malformed or too long URL."; return 400; }
    if (target.find(' ') != std::string::npos) { why = "Malformed URL."; return 400; }

    const std::size_t q = target.find('?');
    const std::string rawPath = target.substr(0, q);
    if (!percentDecode(rawPath, false, req.path) || hasControlChars(req.path, false)) { why = "Bad escape in the URL."; return 400; }
    if (q != std::string::npos) {
        const std::string rawQuery = target.substr(q + 1);
        std::size_t pos = 0;
        int params = 0;
        while (pos <= rawQuery.size() && !rawQuery.empty()) {
            std::size_t amp = rawQuery.find('&', pos);
            if (amp == std::string::npos) amp = rawQuery.size();
            const std::string pair = rawQuery.substr(pos, amp - pos);
            if (!pair.empty()) {
                if (++params > 32) { why = "Too many query parameters."; return 400; }
                const std::size_t eq = pair.find('=');
                std::string k, v;
                if (!percentDecode(pair.substr(0, eq), true, k) ||
                    (eq != std::string::npos && !percentDecode(pair.substr(eq + 1), true, v)) ||
                    hasControlChars(k, false) || hasControlChars(v, false)) {
                    why = "Bad escape in the query string.";
                    return 400;
                }
                req.query.emplace(k, v);   // if a name repeats, the first one wins
            }
            pos = amp + 1;
        }
    }

    int headers = 0;
    std::size_t pos = lineEnd == std::string::npos ? head.size() : lineEnd + 2;
    while (pos < head.size()) {
        std::size_t e = head.find("\r\n", pos);
        if (e == std::string::npos) e = head.size();
        const std::string line = head.substr(pos, e - pos);
        pos = e + 2;
        if (line.empty()) continue;
        if (++headers > 64) { why = "Too many headers."; return 431; }
        const std::size_t colon = line.find(':');
        if (colon == std::string::npos || colon == 0) { why = "Malformed header."; return 400; }
        std::string name = line.substr(0, colon);
        for (char& c : name) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
            if (!ok) { why = "Malformed header name."; return 400; }
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        const std::string value = trim(line.substr(colon + 1));
        if (hasControlChars(value, true)) { why = "Control characters in a header."; return 400; }
        if (name == "host" && req.headers.count("host")) { why = "Duplicate Host header."; return 400; }
        if (name == "content-length" && req.headers.count("content-length")) { why = "Duplicate Content-Length header."; return 400; }
        if (name == "transfer-encoding") { why = "Chunked requests are not supported."; return 400; }
        if (name == "content-length") {
            if (value.empty() || value.size() > 12) { why = "Malformed Content-Length."; return 400; }
            for (char c : value) {
                if (c < '0' || c > '9') { why = "Malformed Content-Length."; return 400; }
            }
            const unsigned long long cl = std::strtoull(value.c_str(), nullptr, 10);
            if (req.method != "POST" && cl != 0) { why = "Request bodies are only allowed on POST."; return 400; }
            if (cl > maxBodyBytes) { why = "Request body is too large."; return 413; }
            contentLengthOut = static_cast<std::size_t>(cl);
        }
        req.headers.emplace(name, value);
    }
    return 0;
}

#ifdef _WIN32
struct WinsockGuard {   // WSAStartup / WSACleanup are reference counted by Windows, so pairing them is safe
    bool ok = false;
    WinsockGuard() { WSADATA d; ok = (WSAStartup(MAKEWORD(2, 2), &d) == 0); }
    ~WinsockGuard() { if (ok) WSACleanup(); }
};
#endif

}  // namespace

HttpServer::HttpServer(Handler handler, Options options)
    : handler_(std::move(handler)), options_(options), listenSocket_(kNoSocket) {}

HttpServer::~HttpServer() { stop(); }

bool HttpServer::listen(std::string& error) {
#ifdef _WIN32
    WSADATA d;
    if (WSAStartup(MAKEWORD(2, 2), &d) != 0) { error = "Could not start Winsock."; return false; }
    winsockStarted_ = true;
#endif
    sock_t s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s == kBadSocket) { error = "Could not create a socket."; return false; }

    int one = 1;
#ifdef _WIN32
    // Windows: stop any other program from binding the same port (SO_REUSEADDR would allow that hijack).
    ::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&one), sizeof(one));
#else
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));   // quick restart after Ctrl+C
#endif

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<unsigned short>(options_.port));
    ::inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);   // loopback ONLY: unreachable from other machines
    if (::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        closeSock(s);
        error = "Port " + std::to_string(options_.port) + " is already in use or not allowed. Try --port <another number>.";
        return false;
    }
    if (::listen(s, 16) != 0) { closeSock(s); error = "listen() failed."; return false; }

    sockaddr_in bound{};
#ifdef _WIN32
    int len = sizeof(bound);
#else
    socklen_t len = sizeof(bound);
#endif
    ::getsockname(s, reinterpret_cast<sockaddr*>(&bound), &len);
    port_ = ntohs(bound.sin_port);
    listenSocket_ = static_cast<std::uintptr_t>(s);
    return true;
}

void HttpServer::startAccepting() {
    if (listenSocket_ == kNoSocket || running_.exchange(true)) return;
    acceptThread_ = std::thread([this] { acceptLoop(); });
}

void HttpServer::stop() {
    if (running_.exchange(false)) {
        if (acceptThread_.joinable()) acceptThread_.join();
        // Let requests that are already running finish (they are all time-limited).
        for (int i = 0; i < 200 && active_.load() > 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (listenSocket_ != kNoSocket) {
        closeSock(static_cast<sock_t>(listenSocket_));
        listenSocket_ = kNoSocket;
    }
#ifdef _WIN32
    if (winsockStarted_) { WSACleanup(); winsockStarted_ = false; }
#endif
}

void HttpServer::acceptLoop() {
    const sock_t ls = static_cast<sock_t>(listenSocket_);
    while (running_.load()) {
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(ls, &fds);
        timeval tv{};
        tv.tv_sec = 0;
        tv.tv_usec = 200 * 1000;   // wake up 5x per second to notice stop()
        const int nfds = kSelectNfdsOffset ? static_cast<int>(ls) + 1 : 0;   // POSIX wants highest fd + 1, Winsock ignores it
        const int r = ::select(nfds, &fds, nullptr, nullptr, &tv);
        if (r <= 0) continue;

        sockaddr_in peer{};
#ifdef _WIN32
        int plen = sizeof(peer);
#else
        socklen_t plen = sizeof(peer);
#endif
        sock_t c = ::accept(ls, reinterpret_cast<sockaddr*>(&peer), &plen);
        if (c == kBadSocket) continue;

        // Belt and braces: we only bound to loopback, but refuse anything that is not 127.x.x.x anyway.
        if ((ntohl(peer.sin_addr.s_addr) >> 24) != 127) { closeSock(c); continue; }

        if (active_.load() >= options_.maxConnections) {
            setTimeouts(c, 1000);
            sendAll(c, simpleError(503, "busy", "Too many connections at once."));
            closeSock(c);
            continue;
        }
        ++active_;
        const std::uintptr_t cs = static_cast<std::uintptr_t>(c);
        std::thread([this, cs] {
            serve(cs);
            --active_;
        }).detach();
    }
}

void HttpServer::serve(std::uintptr_t clientSocket) {
    const sock_t c = static_cast<sock_t>(clientSocket);
    setTimeouts(c, options_.ioTimeoutMs);

    // ---- read the request head (everything up to the empty line) ----
    std::string buf;
    char tmp[1024];
    std::string head;
    int failStatus = 0;
    const char* failWhy = "";
    const auto started = std::chrono::steady_clock::now();
    while (true) {
        const std::size_t end = buf.find("\r\n\r\n");
        if (end != std::string::npos) { head = buf.substr(0, end); break; }
        if (buf.size() > options_.maxHeaderBytes) { failStatus = 431; failWhy = "The request headers are too large."; break; }
        if (std::chrono::steady_clock::now() - started > std::chrono::milliseconds(options_.ioTimeoutMs * 2)) {
            failStatus = 408; failWhy = "The request took too long."; break;   // slow-drip clients
        }
        const int n = static_cast<int>(::recv(c, tmp, sizeof(tmp), 0));
        if (n == 0) { closeSock(c); return; }                    // client left without sending anything
        if (n < 0) {
            if (wasTimeout()) { failStatus = 408; failWhy = "The request timed out."; break; }
            closeSock(c);
            return;
        }
        buf.append(tmp, static_cast<std::size_t>(n));
    }

    std::string response;
    if (failStatus != 0) {
        response = simpleError(failStatus, failStatus == 408 ? "timeout" : "request_too_large", failWhy);
    } else {
        HttpRequest req;
        const char* why = "";
        std::size_t contentLength = 0;
        const int bad = parseRequestHead(head, options_.maxBodyBytes, req, contentLength, why);
        if (bad != 0) {
            const char* code = bad == 431 ? "request_too_large" : (bad == 413 ? "payload_too_large" : "bad_request");
            response = simpleError(bad, code, why);
        } else {
            // Read any remaining body bytes up to Content-Length (for POST).
            const std::size_t bodyStart = head.size() + 4;
            if (contentLength > 0) {
                if (buf.size() > bodyStart) req.body.append(buf, bodyStart, std::min(contentLength, buf.size() - bodyStart));
                while (req.body.size() < contentLength) {
                    if (std::chrono::steady_clock::now() - started > std::chrono::milliseconds(options_.ioTimeoutMs * 2)) {
                        failStatus = 408; failWhy = "The request body took too long."; break;
                    }
                    const std::size_t need = std::min<std::size_t>(sizeof(tmp), contentLength - req.body.size());
                    const int n = static_cast<int>(::recv(c, tmp, static_cast<int>(need), 0));
                    if (n == 0) { failStatus = 400; failWhy = "Incomplete request body."; break; }
                    if (n < 0) {
                        if (wasTimeout()) { failStatus = 408; failWhy = "The request body timed out."; break; }
                        closeSock(c);
                        return;
                    }
                    req.body.append(tmp, static_cast<std::size_t>(n));
                }
            }
            if (failStatus != 0) {
                response = simpleError(failStatus, failStatus == 408 ? "timeout" : "bad_request", failWhy);
            } else {
                try {
                    response = serialize(handler_(req));
                } catch (const std::exception&) {
                    response = simpleError(500, "internal_error", "Internal error.");
                } catch (...) {
                    response = simpleError(500, "internal_error", "Internal error.");
                }
            }
        }
    }
    sendAll(c, response);
#ifdef _WIN32
    ::shutdown(c, SD_SEND);
#else
    ::shutdown(c, SHUT_WR);
#endif
    closeSock(c);
}

std::string HttpServer::rawRequest(int port, const std::string& bytes, int timeoutMs, const std::string& address) {
#ifdef _WIN32
    WinsockGuard guard;
#endif
    sock_t s = ::socket(AF_INET, SOCK_STREAM, 0);
    if (s == kBadSocket) return "";
    setTimeouts(s, timeoutMs);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<unsigned short>(port));
    if (::inet_pton(AF_INET, address.c_str(), &addr.sin_addr) != 1) { closeSock(s); return ""; }
    if (::connect(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) { closeSock(s); return ""; }
    sendAll(s, bytes);
    std::string out;
    char tmp[2048];
    while (true) {
        const int n = static_cast<int>(::recv(s, tmp, sizeof(tmp), 0));
        if (n <= 0) break;
        out.append(tmp, static_cast<std::size_t>(n));
    }
    closeSock(s);
    return out;
}
