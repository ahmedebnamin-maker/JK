// Tests for the AI client (ai_client.cpp). Portable, no network: the HTTPS call is replaced by a fake transport.
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>

#include "ai_client.h"

namespace {

int g_checks = 0;
int g_failures = 0;

void check(bool ok, const char* what) {
    ++g_checks;
    if (!ok) {
        ++g_failures;
        std::cout << "FAIL: " << what << "\n";
    }
}

bool contains(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

const char* kEndpoint = "https://generativelanguage.googleapis.com/v1beta/models/test-model:generateContent";
const char* kKey = "SECRET-KEY-123";

// A transport that records the request and answers with whatever the test set up.
class FakeTransport : public IAiTransport {
public:
    mutable AiHttpRequest last;
    mutable int calls = 0;
    AiHttpResponse answer;
    AiHttpResponse post(const AiHttpRequest& request) const override {
        last = request;
        ++calls;
        return answer;
    }
};

AiHttpResponse http(int status, const std::string& body) {
    AiHttpResponse r;
    r.status = status;
    r.body = body;
    return r;
}

std::string reply(const std::string& parts, const std::string& finish = "STOP") {
    return "{\"candidates\":[{\"content\":{\"role\":\"model\",\"parts\":[" + parts + "]},\"finishReason\":\"" + finish + "\"}]}";
}

AiConfig config() {
    AiConfig c;
    c.endpoint = kEndpoint;
    c.apiKey = kKey;
    return c;
}

// ---------------------------------------------------------------------------

void testEndpoint() {
    std::string origin, path;
    AiError e;
    check(GeminiClient::splitEndpoint(kEndpoint, origin, path, e), "endpoint: a normal https URL is accepted");
    check(origin == "https://generativelanguage.googleapis.com" && path == "/v1beta/models/test-model:generateContent",
          "endpoint: split into origin and path (the old code threw the path away)");
    check(GeminiClient::splitEndpoint("https://example.com:8443", origin, path, e) && origin == "https://example.com:8443" && path == "/",
          "endpoint: no path -> /");
    check(GeminiClient::splitEndpoint("https://example.com?alt=sse", origin, path, e) && path == "/?alt=sse", "endpoint: query without path");
    check(GeminiClient::splitEndpoint("http://localhost:11434/api/x", origin, path, e) && origin == "http://localhost:11434",
          "endpoint: plain http is fine for localhost");
    check(GeminiClient::splitEndpoint("http://127.0.0.1:8080/x", origin, path, e), "endpoint: plain http is fine for 127.0.0.1");

    check(!GeminiClient::splitEndpoint("http://example.com/x", origin, path, e) && e.code == AiErrorCode::InsecureEndpoint,
          "endpoint: plain http to a remote host is refused (key would travel in clear text)");
    check(!GeminiClient::splitEndpoint("http://localhost.evil.com/x", origin, path, e) && e.code == AiErrorCode::InsecureEndpoint,
          "endpoint: 'localhost.evil.com' is not localhost");
    check(!GeminiClient::splitEndpoint("https://example.com/x?key=abc", origin, path, e) && e.code == AiErrorCode::InvalidEndpoint,
          "endpoint: a key inside the URL is refused");
    check(!GeminiClient::splitEndpoint("https://example.com/x?API_KEY=abc", origin, path, e), "endpoint: key= in any case is refused");
    check(!GeminiClient::splitEndpoint("https://user:pw@example.com/x", origin, path, e), "endpoint: user:password@ is refused");
    check(!GeminiClient::splitEndpoint("ftp://example.com/x", origin, path, e), "endpoint: other schemes are refused");
    check(!GeminiClient::splitEndpoint("example.com/x", origin, path, e), "endpoint: no scheme is refused");
    check(!GeminiClient::splitEndpoint("https://", origin, path, e), "endpoint: no host is refused");
    check(!GeminiClient::splitEndpoint("https://exa mple.com/x", origin, path, e), "endpoint: spaces are refused");
    check(!GeminiClient::splitEndpoint("https://example.com/x\r\nHost: evil", origin, path, e), "endpoint: CR/LF is refused");
    check(!GeminiClient::splitEndpoint("https://example.com:99999/x", origin, path, e), "endpoint: port out of range is refused");
    check(!GeminiClient::splitEndpoint("https://example.com:80a/x", origin, path, e), "endpoint: non-numeric port is refused");
    check(!GeminiClient::splitEndpoint("https://example.com/x#frag", origin, path, e), "endpoint: fragment is refused");
    check(!GeminiClient::splitEndpoint("https://exa_mple.com/x", origin, path, e), "endpoint: odd characters in the host are refused");
}

void testRequestBody() {
    check(GeminiClient::buildRequestBody("hi") == "{\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":\"hi\"}]}]}",
          "body: exact shape for a simple message");
    const std::string b = GeminiClient::buildRequestBody("a\"b\\c\nd\te\r\x01 f");
    check(contains(b, "a\\\"b\\\\c\\nd\\te\\r\\u0001 f"), "body: quotes, backslashes, newlines and control characters are escaped");
    check(contains(GeminiClient::buildRequestBody("caf\xC3\xA9 \xF0\x9F\x98\x80"), "caf\xC3\xA9 \xF0\x9F\x98\x80"), "body: valid UTF-8 is kept as it is");
    check(contains(GeminiClient::buildRequestBody("a\xFF" "b"), "a\xEF\xBF\xBD" "b"), "body: an invalid byte becomes U+FFFD");
    check(contains(GeminiClient::buildRequestBody("x\xC0\xAF y"), "\xEF\xBF\xBD"), "body: overlong UTF-8 is replaced");
    check(contains(GeminiClient::buildRequestBody("x\xED\xA0\x80 y"), "\xEF\xBF\xBD"), "body: an encoded surrogate is replaced");
}

void testRequestIsSentCorrectly() {
    auto fake = std::make_shared<FakeTransport>();
    fake->answer = http(200, reply("{\"text\":\"ok\"}"));
    AiConfig c = config();
    c.timeoutSeconds = 7;
    const GeminiClient client(c, fake);
    const AiResult r = client.ask("hello");
    check(r.ok && r.text == "ok", "request: a good answer is returned");
    check(fake->calls == 1, "request: exactly one HTTP call");
    check(fake->last.origin == "https://generativelanguage.googleapis.com", "request: origin");
    check(fake->last.path == "/v1beta/models/test-model:generateContent", "request: the full path reaches the transport");
    check(!contains(fake->last.path, kKey) && !contains(fake->last.origin, kKey) && !contains(fake->last.body, kKey),
          "request: the key is NOT in the URL or the body");
    bool keyHeader = false, jsonType = false;
    for (const auto& h : fake->last.headers) {
        if (h.first == "x-goog-api-key" && h.second == kKey) keyHeader = true;
        if (h.first == "Content-Type" && h.second == "application/json") jsonType = true;
    }
    check(keyHeader, "request: the key travels in the x-goog-api-key header");
    check(jsonType, "request: Content-Type is application/json");
    check(fake->last.timeoutSeconds == 7, "request: the timeout reaches the transport");
}

void testReplyParsing() {
    const std::size_t big = 64 * 1024;
    AiResult r = GeminiClient::parseReply(200, reply("{\"text\":\"Hello \"},{\"text\":\"world\"}"), big);
    check(r.ok && r.text == "Hello world", "reply: several parts are joined (the old code kept only the first)");

    r = GeminiClient::parseReply(200, reply("{\"text\":\"thinking...\",\"thought\":true},{\"text\":\"answer\"}"), big);
    check(r.ok && r.text == "answer", "reply: 'thought' parts are skipped");

    r = GeminiClient::parseReply(200, reply("{\"text\":\"line1\\nline2 \\u00e9 \\ud83d\\ude00 \\\"q\\\"\"}"), big);
    check(r.ok && r.text == "line1\nline2 \xC3\xA9 \xF0\x9F\x98\x80 \"q\"", "reply: JSON escapes, \\u and surrogate pairs are decoded");

    r = GeminiClient::parseReply(200, reply("{\"text\":\"x\\ud83dy\"}"), big);
    check(r.ok && contains(r.text, "\xEF\xBF\xBD"), "reply: a lone surrogate becomes U+FFFD");

    r = GeminiClient::parseReply(200, reply("{\"text\":\"a\\u0007b\"}"), big);
    check(r.ok && r.text == "a b", "reply: control characters in the answer are neutralised");

    r = GeminiClient::parseReply(200, "{\"promptFeedback\":{\"blockReason\":\"SAFETY\"}}", big);
    check(!r.ok && r.error.code == AiErrorCode::Blocked, "reply: a blocked prompt -> Blocked");

    r = GeminiClient::parseReply(200, "{\"candidates\":[{\"finishReason\":\"SAFETY\"}]}", big);
    check(!r.ok && r.error.code == AiErrorCode::Blocked, "reply: an answer stopped by safety filters -> Blocked");

    r = GeminiClient::parseReply(200, "{\"candidates\":[]}", big);
    check(!r.ok && r.error.code == AiErrorCode::EmptyReply, "reply: no candidates -> EmptyReply");

    r = GeminiClient::parseReply(200, reply(""), big);
    check(!r.ok && r.error.code == AiErrorCode::EmptyReply, "reply: no parts -> EmptyReply");

    r = GeminiClient::parseReply(200, "not json", big);
    check(!r.ok && r.error.code == AiErrorCode::BadResponse, "reply: invalid JSON -> BadResponse");
    r = GeminiClient::parseReply(200, "", big);
    check(!r.ok && r.error.code == AiErrorCode::BadResponse, "reply: empty body -> BadResponse");
    r = GeminiClient::parseReply(200, "[1,2]", big);
    check(!r.ok && r.error.code == AiErrorCode::BadResponse, "reply: JSON that is not an object -> BadResponse");
    r = GeminiClient::parseReply(200, reply("{\"text\":\"cut off") , big);
    check(!r.ok && r.error.code == AiErrorCode::BadResponse, "reply: truncated JSON -> BadResponse");
    r = GeminiClient::parseReply(200, reply("{\"text\":\"x\"}") + " trailing", big);
    check(!r.ok && r.error.code == AiErrorCode::BadResponse, "reply: trailing garbage -> BadResponse");

    r = GeminiClient::parseReply(200, reply("{\"text\":123}"), big);
    check(!r.ok && r.error.code == AiErrorCode::EmptyReply, "reply: a non-text 'text' field is ignored, not a crash");

    // Very deep nesting must be refused, not crash the program.
    std::string deep = "{\"candidates\":";
    for (int i = 0; i < 5000; ++i) deep += "[";
    for (int i = 0; i < 5000; ++i) deep += "]";
    deep += "}";
    r = GeminiClient::parseReply(200, deep, big);
    check(!r.ok && r.error.code == AiErrorCode::BadResponse, "reply: 5000 levels of nesting -> BadResponse (no stack overflow)");

    // A long answer is cut at a character boundary.
    std::string longText;
    for (int i = 0; i < 100; ++i) longText += "\xC3\xA9";   // 200 bytes
    r = GeminiClient::parseReply(200, reply("{\"text\":\"" + longText + "\"}"), 51);
    check(r.ok && r.text.size() == 50, "reply: cut to the byte limit without splitting a character");

    // HTTP errors.
    r = GeminiClient::parseReply(401, "{\"error\":{\"message\":\"API key not valid\"}}", big);
    check(!r.ok && r.error.code == AiErrorCode::Unauthorized && r.error.httpStatus == 401 && contains(r.error.message, "API key not valid"),
          "http: 401 -> Unauthorized with the service's message");
    r = GeminiClient::parseReply(403, "", big);
    check(!r.ok && r.error.code == AiErrorCode::Unauthorized, "http: 403 -> Unauthorized");
    r = GeminiClient::parseReply(429, "{}", big);
    check(!r.ok && r.error.code == AiErrorCode::RateLimited && r.error.httpStatus == 429, "http: 429 -> RateLimited");
    r = GeminiClient::parseReply(500, "<html>oops</html>", big);
    check(!r.ok && r.error.code == AiErrorCode::HttpError && r.error.httpStatus == 500 && !contains(r.error.message, "<html>"),
          "http: 500 -> HttpError, the raw body is not echoed");
    r = GeminiClient::parseReply(302, "", big);
    check(!r.ok && r.error.code == AiErrorCode::HttpError, "http: a redirect is an error");
}

void testAskFailures() {
    auto fake = std::make_shared<FakeTransport>();
    fake->answer = http(200, reply("{\"text\":\"ok\"}"));

    check(GeminiClient(config(), fake).ask("").error.code == AiErrorCode::EmptyMessage, "ask: empty message");
    check(GeminiClient(config(), fake).ask("  \n\t ").error.code == AiErrorCode::EmptyMessage, "ask: blank message");
    AiConfig small = config();
    small.maxMessageBytes = 10;
    check(GeminiClient(small, fake).ask("this is longer than ten bytes").error.code == AiErrorCode::MessageTooLarge, "ask: message too large");
    check(fake->calls == 0, "ask: nothing was sent for those refused messages");

    AiConfig c = config();
    c.apiKey.clear();
    check(GeminiClient(c, fake).ask("hi").error.code == AiErrorCode::NotConfigured, "ask: no key -> NotConfigured");
    c = config();
    c.endpoint.clear();
    check(GeminiClient(c, fake).ask("hi").error.code == AiErrorCode::NotConfigured, "ask: no endpoint -> NotConfigured");
    check(!GeminiClient(c, fake).configured(), "configured(): false without endpoint");
    check(GeminiClient(config(), fake).configured(), "configured(): true with both");
    c = config();
    c.apiKey = "bad\r\nX-Evil: 1";
    check(GeminiClient(c, fake).ask("hi").error.code == AiErrorCode::NotConfigured, "ask: a key with CR/LF is refused (header injection)");
    c = config();
    c.endpoint = "http://example.com/x";
    check(GeminiClient(c, fake).ask("hi").error.code == AiErrorCode::InsecureEndpoint, "ask: insecure endpoint is refused");
    check(fake->calls == 0, "ask: nothing was sent for those refused configurations");

    // Network problems.
    fake->answer = AiHttpResponse();
    fake->answer.timedOut = true;
    check(GeminiClient(config(), fake).ask("hi").error.code == AiErrorCode::Timeout, "ask: timeout");
    fake->answer = AiHttpResponse();
    fake->answer.transportError = std::string("Connection refused while using ") + kKey;
    AiResult r = GeminiClient(config(), fake).ask("hi");
    check(r.error.code == AiErrorCode::Network, "ask: no connection -> Network");
    check(!contains(r.error.message, kKey), "ask: the key never appears in an error message (network)");

    fake->answer = http(400, std::string("{\"error\":{\"message\":\"bad request for ") + kKey + "\"}}");
    r = GeminiClient(config(), fake).ask("hi");
    check(!r.ok && r.error.code == AiErrorCode::HttpError && !contains(r.error.message, kKey), "ask: the key never appears in an error message (HTTP)");

    // No transport at all (built without HTTPS support): a clear error. Skipped when a real transport is built in.
    if (!makeHttplibTransport()) {
        check(GeminiClient(config()).ask("hi").error.code == AiErrorCode::NoTransport, "ask: no transport in this build -> NoTransport");
    }

    check(std::string(aiErrorName(AiErrorCode::Timeout)) == "timeout" && std::string(aiErrorName(AiErrorCode::RateLimited)) == "rate_limited",
          "aiErrorName: stable names");
}

void testSanitize() {
    check(sanitizeUntrustedText("plain", 100) == "plain", "sanitize: plain text unchanged");
    check(sanitizeUntrustedText("a\x01\x1B[31mb\r\nc\td", 100) == "a  [31mb \nc\td", "sanitize: control characters -> spaces, \\n and \\t kept");
    check(sanitizeUntrustedText("a\xFFz", 100) == "a\xEF\xBF\xBDz", "sanitize: invalid UTF-8 -> U+FFFD");
    check(sanitizeUntrustedText("abcdef", 3) == "abc", "sanitize: cut to the limit");
    check(sanitizeUntrustedText("\xC3\xA9\xC3\xA9", 3) == "\xC3\xA9", "sanitize: never splits a character");
    check(sanitizeUntrustedText("", 10).empty(), "sanitize: empty stays empty");
}

void testEnvironment() {
#ifndef _WIN32
    setenv("AI_ENDPOINT", "  https://example.com/m:generateContent \n", 1);
    setenv("AI_API_KEY", "  k123\n", 1);
    setenv("AI_TIMEOUT_SECONDS", "25", 1);
    AiConfig c = GeminiClient::configFromEnvironment();
    check(c.endpoint == "https://example.com/m:generateContent" && c.apiKey == "k123", "env: values are read and trimmed (a pasted newline is harmless)");
    check(c.timeoutSeconds == 25, "env: AI_TIMEOUT_SECONDS is read");
    setenv("AI_TIMEOUT_SECONDS", "9999", 1);
    check(GeminiClient::configFromEnvironment().timeoutSeconds == 10, "env: a silly timeout falls back to the default");
    setenv("AI_TIMEOUT_SECONDS", "abc", 1);
    check(GeminiClient::configFromEnvironment().timeoutSeconds == 10, "env: a non-number timeout falls back to the default");
    unsetenv("AI_ENDPOINT");
    unsetenv("AI_API_KEY");
    unsetenv("AI_TIMEOUT_SECONDS");
    c = GeminiClient::configFromEnvironment();
    check(c.endpoint.empty() && c.apiKey.empty(), "env: missing variables -> empty config");
    check(!GeminiClient(c).configured() && GeminiClient(c).ask("hi").error.code == AiErrorCode::NotConfigured,
          "env: without the variables nothing is sent");
#endif
}

// Random and half-valid answers must never crash or hang (run this binary under ASan/UBSan too).
void testGarbage() {
    std::mt19937 rng(12345);
    const std::string good = reply("{\"text\":\"Hello\"},{\"text\":\"\\u00e9\"}");
    for (int i = 0; i < 3000; ++i) {
        std::string s;
        if (i % 3 == 0) {
            const std::size_t n = rng() % 200;
            for (std::size_t k = 0; k < n; ++k) s += static_cast<char>(rng() & 0xFF);
        } else {
            s = good;
            const int edits = 1 + static_cast<int>(rng() % 4);
            for (int k = 0; k < edits && !s.empty(); ++k) {
                const std::size_t pos = rng() % s.size();
                if (rng() % 2) s[pos] = static_cast<char>(rng() & 0xFF);
                else s.erase(pos, 1 + rng() % 3);
            }
        }
        const AiResult r = GeminiClient::parseReply(i % 5 == 0 ? 500 : 200, s, 1024);
        if (r.ok && r.text.empty()) { check(false, "garbage: an ok result must carry text"); break; }
    }
    check(true, "garbage: 3000 random / corrupted answers handled without crashing");
}

}  // namespace

int runAiTests() {
    g_checks = 0;
    g_failures = 0;
    testEndpoint();
    testRequestBody();
    testRequestIsSentCorrectly();
    testReplyParsing();
    testAskFailures();
    testSanitize();
    testEnvironment();
    testGarbage();
    std::cout << (g_checks - g_failures) << "/" << g_checks << " AI client checks passed\n";
    return g_failures;
}
