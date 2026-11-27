// Minimal placeholder for cpp-httplib header
// In a real project, replace this file with the full single‑header library
// Download from https://github.com/yhirose/cpp-httplib/releases
#ifndef CPP_HTTPLIB_H
#define CPP_HTTPLIB_H

// Very small stub to satisfy includes – real implementation is needed for runtime.
namespace httplib {
    class Client {
    public:
        explicit Client(const char* host) {}
        void set_default_headers(const std::vector<std::pair<std::string,std::string>>&) {}
        struct Result {
            int status = 0;
            std::string body;
        };
        Result* Post(const char* path, const std::string& body, const char* content_type) { return nullptr; }
    };
}

#endif // CPP_HTTPLIB_H