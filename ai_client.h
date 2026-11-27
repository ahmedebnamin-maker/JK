#pragma once

// AI client for Google Gemini ("generateContent" endpoints).
//
// PRIVACY: this is the ONLY part of the program that sends data off the PC. Whatever text you pass to
// ask() goes to the AI service. Nothing is sent unless AI_ENDPOINT and AI_API_KEY are both set.
// Never put things the user did not agree to share (file paths, user names, full process lists) in a prompt,
// and run any text that comes from outside (process names, folder names) through sanitizeUntrustedText().
// The reply is also untrusted text: show it, never execute it or use it to pick a file or a command.
//
// Environment variables:
//   AI_ENDPOINT         full URL, WITHOUT the key, e.g.
//                       https://generativelanguage.googleapis.com/v1beta/models/<model>:generateContent
//                       (<model> = a current model name from the Gemini documentation)
//   AI_API_KEY          the secret key. It is sent in the "x-goog-api-key" header, never in the URL.
//   AI_TIMEOUT_SECONDS  optional, 1..60 (default 10).
// Do not ship your own key inside a program you give to other people: use a small server of yours in the
// middle, or let each user set their own key.
//
// Layers (so everything except the real network call is tested without a network):
//   GeminiClient  : builds the request, checks the endpoint, reads the reply, maps every failure to an AiErrorCode
//   IAiTransport  : "send these bytes over HTTPS". The real one is ai_http_transport.cpp (needs cpp-httplib + OpenSSL,
//                   see the Makefile/CMake); tests use a fake.

#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

enum class AiErrorCode {
    NotConfigured,     // endpoint or key missing / key has invalid characters
    InvalidEndpoint,   // endpoint is not a usable URL (or contains the key)
    InsecureEndpoint,  // plain http:// to a remote host: the key would travel in clear text
    EmptyMessage,
    MessageTooLarge,
    NoTransport,       // the program was built without HTTPS support
    Timeout,
    Network,           // connection refused, DNS, TLS, ...
    Unauthorized,      // HTTP 401 / 403: wrong or not allowed key
    RateLimited,       // HTTP 429
    HttpError,         // any other non-200 answer
    BadResponse,       // answer is not the JSON we expect
    Blocked,           // the service refused the prompt or the answer (safety filters)
    EmptyReply         // valid answer without any text
};

// Stable text for a code ("not_configured", "timeout", ...), for logs and for the front end.
const char* aiErrorName(AiErrorCode code);

struct AiError {
    AiErrorCode code = AiErrorCode::NotConfigured;
    std::string message;   // short, English, never contains the API key
    int httpStatus = 0;    // only for Unauthorized / RateLimited / HttpError
};

struct AiResult {
    bool ok = false;
    std::string text;      // the reply (valid UTF-8, no control characters), when ok
    AiError error;         // when !ok
};

struct AiConfig {
    std::string endpoint;
    std::string apiKey;
    int timeoutSeconds = 10;                  // connect, send and receive each
    std::size_t maxMessageBytes = 16 * 1024;  // longer prompts are refused before anything is sent
    std::size_t maxReplyBytes = 64 * 1024;    // longer replies are cut (at a character boundary)
};

struct AiHttpRequest {
    std::string origin;   // scheme://host[:port]   (no path)
    std::string path;     // starts with "/", may contain a query string
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    int timeoutSeconds = 10;
};

struct AiHttpResponse {
    int status = 0;            // 0 = no HTTP answer at all (see transportError)
    std::string body;
    bool timedOut = false;
    std::string transportError;
};

class IAiTransport {
public:
    virtual ~IAiTransport() = default;
    // Must not throw. Must not follow redirects (the key header would go to the new host).
    virtual AiHttpResponse post(const AiHttpRequest& request) const = 0;
};

// The real transport (cpp-httplib). nullptr when the program was built without it.
std::shared_ptr<const IAiTransport> makeHttplibTransport();

class IAiClient {
public:
    virtual ~IAiClient() = default;
    virtual AiResult ask(const std::string& userMessage) const = 0;
};

class GeminiClient : public IAiClient {
public:
    // transport == nullptr -> makeHttplibTransport() (and NoTransport errors if that is nullptr too).
    explicit GeminiClient(AiConfig config, std::shared_ptr<const IAiTransport> transport = nullptr);

    static AiConfig configFromEnvironment();

    bool configured() const;   // endpoint and key are both set

    // Never throws. Every failure is an AiResult with ok == false.
    AiResult ask(const std::string& userMessage) const override;

    // --- pure helpers, public so they can be tested ---
    // "https://host[:port]/path?query" -> origin + path. http:// is accepted only for localhost / 127.0.0.1 / [::1].
    static bool splitEndpoint(const std::string& url, std::string& origin, std::string& path, AiError& error);
    // {"contents":[{"role":"user","parts":[{"text":"..."}]}]} with the text escaped; invalid UTF-8 becomes U+FFFD.
    static std::string buildRequestBody(const std::string& userMessage);
    // Reads the HTTP answer. 'status' and 'body' as received.
    static AiResult parseReply(int status, const std::string& body, std::size_t maxReplyBytes);

private:
    AiConfig config_;
    std::shared_ptr<const IAiTransport> transport_;
};

// For text from outside that goes into a prompt: control characters (except \n and \t) become spaces, invalid UTF-8
// becomes U+FFFD, and the result is cut to at most maxBytes without splitting a character.
std::string sanitizeUntrustedText(const std::string& text, std::size_t maxBytes);
