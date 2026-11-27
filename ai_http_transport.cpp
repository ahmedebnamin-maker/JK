// The real HTTPS call for the AI client, using cpp-httplib (single header, https://github.com/yhirose/cpp-httplib).
//
// Build it by putting httplib.h in third_party/ (the Makefile and CMakeLists then define SYSMON_HAVE_HTTPLIB) and,
// for https:// endpoints, building with CPPHTTPLIB_OPENSSL_SUPPORT and linking OpenSSL. Without those, this file is
// empty and GeminiClient answers AiErrorCode::NoTransport.
//
// NOTE: written against the cpp-httplib 0.14+ API and NOT compiled in the environment where it was written (the
// header was not available there). Build it once with your copy of httplib.h and run a real call.

#ifdef SYSMON_HAVE_HTTPLIB

#include "ai_client.h"

#include "httplib.h"

namespace {

class HttplibTransport : public IAiTransport {
public:
    AiHttpResponse post(const AiHttpRequest& request) const override {
        AiHttpResponse out;
        try {
#ifndef CPPHTTPLIB_OPENSSL_SUPPORT
            if (request.origin.compare(0, 8, "https://") == 0) {
                out.transportError = "this build has no TLS support (CPPHTTPLIB_OPENSSL_SUPPORT)";
                return out;
            }
#endif
            httplib::Client client(request.origin);
            client.set_connection_timeout(request.timeoutSeconds, 0);
            client.set_read_timeout(request.timeoutSeconds, 0);
            client.set_write_timeout(request.timeoutSeconds, 0);
            client.set_follow_location(false);   // a redirect would carry the key header to another host
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
            client.enable_server_certificate_verification(true);
#endif
            httplib::Headers headers;
            std::string contentType = "application/json";
            for (const auto& h : request.headers) {
                if (h.first == "Content-Type") contentType = h.second;
                else headers.emplace(h.first, h.second);
            }
            const httplib::Result result = client.Post(request.path, headers, request.body, contentType);
            if (!result) {
                out.timedOut = (result.error() == httplib::Error::ConnectionTimeout);
                out.transportError = httplib::to_string(result.error());
                return out;
            }
            out.status = result->status;
            out.body = result->body;
        } catch (...) {
            out.status = 0;
            out.transportError = "unexpected error in the HTTP library";
        }
        return out;
    }
};

}  // namespace

std::shared_ptr<const IAiTransport> makeHttplibTransport() { return std::make_shared<HttplibTransport>(); }

#endif  // SYSMON_HAVE_HTTPLIB
