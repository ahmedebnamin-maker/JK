#pragma once
// The rules of the local API: which URLs exist, who may call them, and what they return.
// Pure C++ (no sockets): it turns a HttpRequest into a HttpResponse, so every rule can be tested by
// building a request by hand. The sockets live in http_server.*, the numbers in IDataSource.

#include <atomic>
#include <mutex>
#include <string>

#include "data_source.h"
#include "http_types.h"

struct ApiConfig {
    std::string token;              // required for every /api/* URL except /api/health
    int port = 0;                   // the port the server really listens on (used to check the Host header)
    int currentYear = 0;            // 0 = take it from the clock
    double maxScanSeconds = 10.0;   // a folder scan never runs longer than this
};

class ApiService {
public:
    ApiService(IDataSource& source, ApiConfig config);

    void setPort(int port) { port_ = port; }       // the real port is only known after the server has started
    HttpResponse handle(const HttpRequest& request);

    static std::string errorJson(const std::string& code, const std::string& message);
    // Only plain local paths may be scanned: never UNC/network paths (Windows would send the user's
    // credentials to that server), never "..".
    static bool isAllowedScanPath(const std::string& path, std::string& whyNot);

private:
    HttpResponse route(const HttpRequest& request);
    HttpResponse handleDevice();
    HttpResponse handleAssessment(const HttpRequest& request);
    HttpResponse handleLive();
    HttpResponse handleProcesses(const HttpRequest& request);
    HttpResponse handleScan(const HttpRequest& request);
    HttpResponse handleDisks();
    HttpResponse handleAudit();
    HttpResponse handleCatalog();
    HttpResponse handleSimulate(const HttpRequest& request);
    HttpResponse handleTrimProcess(const HttpRequest& request);
    HttpResponse handleReport(const HttpRequest& request);

    bool hostAllowed(const std::string& host) const;
    bool originAllowed(const std::string& origin) const;
    bool tokenOk(const HttpRequest& request) const;
    int year() const;

    IDataSource& source_;
    ApiConfig config_;
    std::atomic<int> port_;
    std::mutex scanMutex_;          // one folder scan at a time
};
