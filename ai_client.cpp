#include "ai_client.h"

#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>

// This file needs no third-party library: the request is a fixed shape and the reply is read with the small
// JSON reader below. Only the real network call (ai_http_transport.cpp) needs cpp-httplib.

namespace {

// ---------------------------------------------------------------------------
// UTF-8
// ---------------------------------------------------------------------------

// Length (1..4) of the valid UTF-8 character at s[i] and its code point, or 0 if the bytes there are not valid.
// Rejects overlong forms, surrogates and values above U+10FFFF.
std::size_t decodeUtf8(const std::string& s, std::size_t i, std::uint32_t& cp) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) { cp = c; return 1; }
    std::size_t n = 0;
    std::uint32_t minimum = 0;
    if (c >= 0xC2 && c <= 0xDF) { n = 2; cp = c & 0x1Fu; minimum = 0x80; }
    else if ((c & 0xF0) == 0xE0) { n = 3; cp = c & 0x0Fu; minimum = 0x800; }
    else if (c >= 0xF0 && c <= 0xF4) { n = 4; cp = c & 0x07u; minimum = 0x10000; }
    else return 0;
    if (i + n > s.size()) return 0;
    for (std::size_t k = 1; k < n; ++k) {
        const unsigned char cc = static_cast<unsigned char>(s[i + k]);
        if ((cc & 0xC0) != 0x80) return 0;
        cp = (cp << 6) | (cc & 0x3Fu);
    }
    if (cp < minimum || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return 0;
    return n;
}

void appendUtf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

const std::size_t kNoLimit = static_cast<std::size_t>(-1);

// Valid UTF-8 out of any bytes (bad bytes -> U+FFFD), at most maxBytes long. With replaceControls, control characters
// other than \n and \t become spaces.
std::string cleanText(const std::string& in, std::size_t maxBytes, bool replaceControls) {
    std::string out;
    out.reserve(in.size() < maxBytes ? in.size() : maxBytes);
    std::size_t i = 0;
    while (i < in.size()) {
        std::uint32_t cp = 0xFFFD;
        std::size_t len = decodeUtf8(in, i, cp);
        if (len == 0) { len = 1; cp = 0xFFFD; }
        if (replaceControls && (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp < 0xA0)) && cp != '\n' && cp != '\t') cp = ' ';
        const std::size_t outLen = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
        if (maxBytes != kNoLimit && out.size() + outLen > maxBytes) break;
        appendUtf8(out, cp);
        i += len;
    }
    return out;
}

std::string trim(const std::string& s) {
    std::size_t b = 0, e = s.size();
    while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string readEnv(const char* name) {
#ifdef _MSC_VER
    char* buffer = nullptr;
    std::size_t length = 0;
    if (_dupenv_s(&buffer, &length, name) != 0 || buffer == nullptr) return std::string();
    const std::string value(buffer);
    std::free(buffer);
    return trim(value);
#else
    const char* value = std::getenv(name);
    return value ? trim(value) : std::string();
#endif
}

AiResult failure(AiErrorCode code, const std::string& message, int httpStatus = 0) {
    AiResult r;
    r.ok = false;
    r.error.code = code;
    r.error.message = message;
    r.error.httpStatus = httpStatus;
    return r;
}

// The key must never appear in a message, even if a server or a library echoes it.
std::string redact(std::string text, const std::string& secret) {
    if (secret.empty()) return text;
    std::size_t pos = 0;
    while ((pos = text.find(secret, pos)) != std::string::npos) {
        text.replace(pos, secret.size(), "[key]");
        pos += 5;
    }
    return text;
}

// ---------------------------------------------------------------------------
// A small, strict JSON reader (depth-limited), enough to read the Gemini answer.
// ---------------------------------------------------------------------------
struct JVal {
    enum Type { Null, Bool, Num, Str, Arr, Obj };
    Type type = Null;
    bool boolean = false;
    std::string str;
    std::vector<JVal> items;          // Arr: the elements.  Obj: the values.
    std::vector<std::string> keys;    // Obj: the keys, same order as items.

    const JVal* get(const char* key) const {
        if (type != Obj) return nullptr;
        for (std::size_t i = 0; i < keys.size(); ++i)
            if (keys[i] == key) return &items[i];
        return nullptr;
    }
    const std::string* text(const char* key) const {
        const JVal* v = get(key);
        return (v && v->type == Str) ? &v->str : nullptr;
    }
};

class JsonReader {
public:
    explicit JsonReader(const std::string& s) : s_(s) {}
    bool parse(JVal& out) {
        skipSpace();
        if (!value(out, 0)) return false;
        skipSpace();
        return pos_ == s_.size();
    }

private:
    static const int kMaxDepth = 32;
    const std::string& s_;
    std::size_t pos_ = 0;

    void skipSpace() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) ++pos_;
    }
    bool literal(const char* word) {
        const std::size_t n = std::strlen(word);
        if (s_.compare(pos_, n, word) == 0) { pos_ += n; return true; }
        return false;
    }
    bool value(JVal& v, int depth) {
        if (depth > kMaxDepth || pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        if (c == '{') return object(v, depth);
        if (c == '[') return array(v, depth);
        if (c == '"') { v.type = JVal::Str; return string(v.str); }
        if (literal("true")) { v.type = JVal::Bool; v.boolean = true; return true; }
        if (literal("false")) { v.type = JVal::Bool; v.boolean = false; return true; }
        if (literal("null")) { v.type = JVal::Null; return true; }
        return number(v);
    }
    bool number(JVal& v) {
        const std::size_t start = pos_;
        bool digit = false;
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        while (pos_ < s_.size()) {
            const char c = s_[pos_];
            if (c >= '0' && c <= '9') digit = true;
            else if (c != '.' && c != 'e' && c != 'E' && c != '+' && c != '-') break;
            ++pos_;
        }
        if (!digit || pos_ == start) return false;
        v.type = JVal::Num;
        return true;
    }
    bool hex4(std::uint32_t& out) {
        if (pos_ + 4 > s_.size()) return false;
        out = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<std::uint32_t>(c - 'A' + 10);
            else return false;
        }
        return true;
    }
    bool string(std::string& out) {
        ++pos_;   // opening quote
        out.clear();
        while (pos_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return false;
            if (c != '\\') { out += static_cast<char>(c); continue; }
            if (pos_ >= s_.size()) return false;
            const char e = s_[pos_++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    std::uint32_t cp = 0;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800 && cp <= 0xDBFF) {   // high surrogate: needs the low one right after it
                        std::uint32_t low = 0;
                        if (pos_ + 1 < s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            const std::size_t save = pos_;
                            pos_ += 2;
                            if (hex4(low) && low >= 0xDC00 && low <= 0xDFFF) cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                            else { pos_ = save; cp = 0xFFFD; }
                        } else {
                            cp = 0xFFFD;
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        cp = 0xFFFD;   // lone low surrogate
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default: return false;
            }
        }
        return false;   // no closing quote
    }
    bool array(JVal& v, int depth) {
        v.type = JVal::Arr;
        ++pos_;
        skipSpace();
        if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
        for (;;) {
            JVal item;
            skipSpace();
            if (!value(item, depth + 1)) return false;
            v.items.push_back(std::move(item));
            skipSpace();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ',') { ++pos_; continue; }
            if (s_[pos_] == ']') { ++pos_; return true; }
            return false;
        }
    }
    bool object(JVal& v, int depth) {
        v.type = JVal::Obj;
        ++pos_;
        skipSpace();
        if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
        for (;;) {
            skipSpace();
            if (pos_ >= s_.size() || s_[pos_] != '"') return false;
            std::string key;
            if (!string(key)) return false;
            skipSpace();
            if (pos_ >= s_.size() || s_[pos_] != ':') return false;
            ++pos_;
            skipSpace();
            JVal item;
            if (!value(item, depth + 1)) return false;
            v.keys.push_back(std::move(key));
            v.items.push_back(std::move(item));
            skipSpace();
            if (pos_ >= s_.size()) return false;
            if (s_[pos_] == ',') { ++pos_; continue; }
            if (s_[pos_] == '}') { ++pos_; return true; }
            return false;
        }
    }
};

bool isBlockingFinishReason(const std::string& reason) {
    return reason == "SAFETY" || reason == "RECITATION" || reason == "BLOCKLIST" || reason == "PROHIBITED_CONTENT" ||
           reason == "SPII";
}

}  // namespace

// ---------------------------------------------------------------------------
// Public helpers
// ---------------------------------------------------------------------------

const char* aiErrorName(AiErrorCode code) {
    switch (code) {
        case AiErrorCode::NotConfigured: return "not_configured";
        case AiErrorCode::InvalidEndpoint: return "invalid_endpoint";
        case AiErrorCode::InsecureEndpoint: return "insecure_endpoint";
        case AiErrorCode::EmptyMessage: return "empty_message";
        case AiErrorCode::MessageTooLarge: return "message_too_large";
        case AiErrorCode::NoTransport: return "no_transport";
        case AiErrorCode::Timeout: return "timeout";
        case AiErrorCode::Network: return "network";
        case AiErrorCode::Unauthorized: return "unauthorized";
        case AiErrorCode::RateLimited: return "rate_limited";
        case AiErrorCode::HttpError: return "http_error";
        case AiErrorCode::BadResponse: return "bad_response";
        case AiErrorCode::Blocked: return "blocked";
        case AiErrorCode::EmptyReply: return "empty_reply";
    }
    return "unknown";
}

std::string sanitizeUntrustedText(const std::string& text, std::size_t maxBytes) {
    return cleanText(text, maxBytes, true);
}

// ---------------------------------------------------------------------------
// GeminiClient
// ---------------------------------------------------------------------------

GeminiClient::GeminiClient(AiConfig config, std::shared_ptr<const IAiTransport> transport)
    : config_(std::move(config)), transport_(std::move(transport)) {
    if (!transport_) transport_ = makeHttplibTransport();
    if (config_.timeoutSeconds < 1) config_.timeoutSeconds = 1;
    if (config_.timeoutSeconds > 60) config_.timeoutSeconds = 60;
}

AiConfig GeminiClient::configFromEnvironment() {
    AiConfig c;
    c.endpoint = readEnv("AI_ENDPOINT");
    c.apiKey = readEnv("AI_API_KEY");
    const std::string t = readEnv("AI_TIMEOUT_SECONDS");
    if (!t.empty() && t.size() <= 2 && t.find_first_not_of("0123456789") == std::string::npos) {
        const int seconds = std::atoi(t.c_str());
        if (seconds >= 1 && seconds <= 60) c.timeoutSeconds = seconds;
    }
    return c;
}

bool GeminiClient::configured() const { return !config_.endpoint.empty() && !config_.apiKey.empty(); }

bool GeminiClient::splitEndpoint(const std::string& url, std::string& origin, std::string& path, AiError& error) {
    auto bad = [&error](AiErrorCode code, const char* message) {
        error.code = code;
        error.message = message;
        error.httpStatus = 0;
        return false;
    };
    for (const char ch : url) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c <= 0x20 || c == 0x7F) return bad(AiErrorCode::InvalidEndpoint, "The AI endpoint contains spaces or control characters.");
    }
    bool https = false;
    std::size_t schemeLength = 0;
    if (url.compare(0, 8, "https://") == 0) { https = true; schemeLength = 8; }
    else if (url.compare(0, 7, "http://") == 0) { schemeLength = 7; }
    else return bad(AiErrorCode::InvalidEndpoint, "The AI endpoint must start with https://.");

    const std::size_t authorityEnd = url.find_first_of("/?#", schemeLength);
    const std::string authority = url.substr(schemeLength, authorityEnd == std::string::npos ? std::string::npos : authorityEnd - schemeLength);
    const std::string rest = authorityEnd == std::string::npos ? std::string() : url.substr(authorityEnd);

    if (authority.empty()) return bad(AiErrorCode::InvalidEndpoint, "The AI endpoint has no host name.");
    if (authority.find('@') != std::string::npos) return bad(AiErrorCode::InvalidEndpoint, "The AI endpoint must not contain a user name or password.");
    if (rest.find('#') != std::string::npos) return bad(AiErrorCode::InvalidEndpoint, "The AI endpoint must not contain a #fragment.");

    std::string host, port;
    if (authority[0] == '[') {
        const std::size_t close = authority.find(']');
        if (close == std::string::npos) return bad(AiErrorCode::InvalidEndpoint, "The AI endpoint has a malformed IPv6 host.");
        host = authority.substr(0, close + 1);
        port = authority.substr(close + 1);
        if (host.size() < 3 || host.find_first_not_of("[]0123456789abcdefABCDEF:") != std::string::npos)
            return bad(AiErrorCode::InvalidEndpoint, "The AI endpoint has a malformed IPv6 host.");
    } else {
        const std::size_t colon = authority.find(':');
        host = authority.substr(0, colon);
        port = colon == std::string::npos ? std::string() : authority.substr(colon);
        if (host.empty() || host.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != std::string::npos)
            return bad(AiErrorCode::InvalidEndpoint, "The AI endpoint has an invalid host name.");
    }
    if (!port.empty()) {
        if (port[0] != ':' || port.size() < 2 || port.size() > 6 || port.find_first_not_of("0123456789", 1) != std::string::npos)
            return bad(AiErrorCode::InvalidEndpoint, "The AI endpoint has an invalid port.");
        const int number = std::atoi(port.c_str() + 1);
        if (number < 1 || number > 65535) return bad(AiErrorCode::InvalidEndpoint, "The AI endpoint has an invalid port.");
    }
    if (!https) {
        const std::string h = lower(host);
        if (h != "localhost" && h != "127.0.0.1" && h != "[::1]")
            return bad(AiErrorCode::InsecureEndpoint, "Plain http:// is allowed only for localhost; use https:// so the key is not sent in clear text.");
    }
    if (lower(rest).find("key=") != std::string::npos)
        return bad(AiErrorCode::InvalidEndpoint, "Do not put the key in AI_ENDPOINT; set it in AI_API_KEY.");

    origin = url.substr(0, schemeLength) + authority;
    if (rest.empty()) path = "/";
    else if (rest[0] == '?') path = "/" + rest;
    else path = rest;
    return true;
}

std::string GeminiClient::buildRequestBody(const std::string& userMessage) {
    const std::string text = cleanText(userMessage, kNoLimit, false);   // valid UTF-8, or the service answers 400
    static const char* const kHex = "0123456789abcdef";
    std::string body = "{\"contents\":[{\"role\":\"user\",\"parts\":[{\"text\":\"";
    body.reserve(body.size() + text.size() + 16);
    for (const char ch : text) {
        const unsigned char c = static_cast<unsigned char>(ch);
        switch (c) {
            case '"': body += "\\\""; break;
            case '\\': body += "\\\\"; break;
            case '\b': body += "\\b"; break;
            case '\f': body += "\\f"; break;
            case '\n': body += "\\n"; break;
            case '\r': body += "\\r"; break;
            case '\t': body += "\\t"; break;
            default:
                if (c < 0x20) {
                    body += "\\u00";
                    body += kHex[c >> 4];
                    body += kHex[c & 0x0F];
                } else {
                    body += ch;
                }
        }
    }
    body += "\"}]}]}";
    return body;
}

AiResult GeminiClient::parseReply(int status, const std::string& body, std::size_t maxReplyBytes) {
    JVal root;
    const bool parsed = JsonReader(body).parse(root) && root.type == JVal::Obj;

    if (status != 200) {
        std::string detail;
        if (parsed) {
            if (const JVal* err = root.get("error"))
                if (const std::string* message = err->text("message")) detail = sanitizeUntrustedText(*message, 200);
        }
        std::string message = "The AI service answered HTTP " + std::to_string(status);
        if (!detail.empty()) message += ": " + detail;
        AiErrorCode code = AiErrorCode::HttpError;
        if (status == 401 || status == 403) code = AiErrorCode::Unauthorized;
        else if (status == 429) code = AiErrorCode::RateLimited;
        return failure(code, message, status);
    }
    if (!parsed) return failure(AiErrorCode::BadResponse, "The AI service answer is not valid JSON.");

    const JVal* candidates = root.get("candidates");
    if (!candidates || candidates->type != JVal::Arr || candidates->items.empty()) {
        if (const JVal* feedback = root.get("promptFeedback"))
            if (const std::string* reason = feedback->text("blockReason"))
                return failure(AiErrorCode::Blocked, "The AI service refused the prompt (" + sanitizeUntrustedText(*reason, 60) + ").");
        return failure(AiErrorCode::EmptyReply, "The AI service answer has no candidates.");
    }

    const JVal& first = candidates->items[0];
    std::string text;
    if (const JVal* content = first.get("content")) {
        if (const JVal* parts = content->get("parts")) {
            if (parts->type == JVal::Arr) {
                for (const JVal& part : parts->items) {
                    const JVal* thought = part.get("thought");
                    if (thought && thought->type == JVal::Bool && thought->boolean) continue;   // the model's notes, not the answer
                    if (const std::string* piece = part.text("text")) text += *piece;
                }
            }
        }
    }
    const std::string* finish = first.text("finishReason");
    text = sanitizeUntrustedText(text, maxReplyBytes);
    if (text.empty()) {
        if (finish && isBlockingFinishReason(*finish))
            return failure(AiErrorCode::Blocked, "The AI service blocked the answer (" + sanitizeUntrustedText(*finish, 40) + ").");
        return failure(AiErrorCode::EmptyReply, "The AI service answer has no text.");
    }
    AiResult ok;
    ok.ok = true;
    ok.text = text;
    return ok;
}

AiResult GeminiClient::ask(const std::string& userMessage) const {
    try {
        if (trim(userMessage).empty()) return failure(AiErrorCode::EmptyMessage, "The message is empty.");
        if (userMessage.size() > config_.maxMessageBytes) return failure(AiErrorCode::MessageTooLarge, "The message is too long to send.");
        if (!configured()) return failure(AiErrorCode::NotConfigured, "AI_ENDPOINT and AI_API_KEY are not both set.");
        for (const char ch : config_.apiKey) {
            const unsigned char c = static_cast<unsigned char>(ch);
            if (c <= 0x20 || c >= 0x7F) return failure(AiErrorCode::NotConfigured, "AI_API_KEY contains characters that are not allowed.");
        }

        AiHttpRequest request;
        AiError endpointError;
        if (!splitEndpoint(config_.endpoint, request.origin, request.path, endpointError))
            return failure(endpointError.code, endpointError.message);
        if (!transport_) return failure(AiErrorCode::NoTransport, "This build has no HTTPS support for the AI client.");

        request.headers.emplace_back("Content-Type", "application/json");
        request.headers.emplace_back("x-goog-api-key", config_.apiKey);
        request.body = buildRequestBody(userMessage);
        request.timeoutSeconds = config_.timeoutSeconds;

        const AiHttpResponse response = transport_->post(request);
        if (response.status == 0) {
            if (response.timedOut) return failure(AiErrorCode::Timeout, "The AI service did not answer in time.");
            std::string why = sanitizeUntrustedText(response.transportError, 120);
            return failure(AiErrorCode::Network, redact("Could not reach the AI service" + (why.empty() ? std::string() : ": " + why) + ".", config_.apiKey));
        }
        AiResult result = parseReply(response.status, response.body, config_.maxReplyBytes);
        if (!result.ok) result.error.message = redact(result.error.message, config_.apiKey);
        return result;
    } catch (const std::exception&) {
        return failure(AiErrorCode::BadResponse, "Unexpected error while talking to the AI service.");
    } catch (...) {
        return failure(AiErrorCode::BadResponse, "Unexpected error while talking to the AI service.");
    }
}

// Without cpp-httplib there is no way to make the HTTPS call; ask() then answers NoTransport.
#ifndef SYSMON_HAVE_HTTPLIB
std::shared_ptr<const IAiTransport> makeHttplibTransport() { return nullptr; }
#endif
