// Tests for the local API: rules (api_service), sockets (http_server), data layer (data_source), token.
// Portable: needs no Windows API. Run with:  core_tests   (or  SystemMonitor.exe --test)
#include <atomic>
#include <chrono>
#include <future>
#include <iostream>
#include <string>
#include <thread>

#include "api_service.h"
#include "data_source.h"
#include "http_server.h"
#include "json_report.h"
#include "secure_random.h"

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

// ---------------------------------------------------------------------------
// A strict JSON checker, so "the endpoint returns valid JSON" is really verified.
// ---------------------------------------------------------------------------
class JsonCheck {
public:
    explicit JsonCheck(const std::string& s) : s_(s) {}
    bool valid() {
        ws();
        if (!value(0)) return false;
        ws();
        return pos_ == s_.size();
    }

private:
    const std::string& s_;
    std::size_t pos_ = 0;

    void ws() { while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\n' || s_[pos_] == '\r' || s_[pos_] == '\t')) ++pos_; }
    bool lit(const char* t) {
        const std::string w(t);
        if (s_.compare(pos_, w.size(), w) != 0) return false;
        pos_ += w.size();
        return true;
    }
    bool digits() {
        const std::size_t start = pos_;
        while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
        return pos_ > start;
    }
    bool number() {
        if (pos_ < s_.size() && s_[pos_] == '-') ++pos_;
        if (pos_ < s_.size() && s_[pos_] == '0') ++pos_;
        else if (!digits()) return false;
        if (pos_ < s_.size() && s_[pos_] == '.') { ++pos_; if (!digits()) return false; }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (!digits()) return false;
        }
        return true;
    }
    bool str() {
        if (pos_ >= s_.size() || s_[pos_] != '"') return false;
        ++pos_;
        while (pos_ < s_.size()) {
            const unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20) return false;
            if (c == '\\') {
                if (pos_ >= s_.size()) return false;
                const char e = s_[pos_++];
                if (e == 'u') {
                    for (int i = 0; i < 4; ++i) {
                        if (pos_ >= s_.size() || !std::isxdigit(static_cast<unsigned char>(s_[pos_]))) return false;
                        ++pos_;
                    }
                } else if (std::string("\"\\/bfnrt").find(e) == std::string::npos) {
                    return false;
                }
            }
        }
        return false;
    }
    bool value(int depth) {
        if (depth > 64 || pos_ >= s_.size()) return false;
        const char c = s_[pos_];
        if (c == '{') {
            ++pos_; ws();
            if (pos_ < s_.size() && s_[pos_] == '}') { ++pos_; return true; }
            while (true) {
                ws();
                if (!str()) return false;
                ws();
                if (pos_ >= s_.size() || s_[pos_++] != ':') return false;
                ws();
                if (!value(depth + 1)) return false;
                ws();
                if (pos_ >= s_.size()) return false;
                if (s_[pos_] == ',') { ++pos_; continue; }
                if (s_[pos_] == '}') { ++pos_; return true; }
                return false;
            }
        }
        if (c == '[') {
            ++pos_; ws();
            if (pos_ < s_.size() && s_[pos_] == ']') { ++pos_; return true; }
            while (true) {
                ws();
                if (!value(depth + 1)) return false;
                ws();
                if (pos_ >= s_.size()) return false;
                if (s_[pos_] == ',') { ++pos_; continue; }
                if (s_[pos_] == ']') { ++pos_; return true; }
                return false;
            }
        }
        if (c == '"') return str();
        if (c == 't') return lit("true");
        if (c == 'f') return lit("false");
        if (c == 'n') return lit("null");
        return number();
    }
};

bool validJson(const std::string& s) { return JsonCheck(s).valid(); }

// ---------------------------------------------------------------------------
// Fake data sources: this is why IDataSource is an interface.
// ---------------------------------------------------------------------------
class ThrowingSource : public DemoDataSource {
public:
    HardwareInfo hardware() override { throw std::runtime_error("secret internal detail C:\\private\\path"); }
};

class FewSamplesSource : public DemoDataSource {
public:
    LiveView live() override {
        LiveView v = DemoDataSource::live();
        v.averagedSamples = 2;   // too few readings: one spike could be deciding
        return v;
    }
};

// Only the FIRST scan blocks (until the test releases it); later scans return at once.
class SlowScanSource : public DemoDataSource {
public:
    std::promise<void> started;
    std::promise<void> release;
    ScanResult scan(const std::string& root, std::size_t topN, double seconds) override {
        if (firstCall_.exchange(false)) {
            started.set_value();
            release.get_future().wait();
        }
        return DemoDataSource::scan(root, topN, seconds);
    }

private:
    std::atomic<bool> firstCall_{true};
};

// ---------------------------------------------------------------------------
const char* kToken = "0123456789abcdef0123456789abcdef";
const int kPort = 9000;

HttpRequest makeReq(const std::string& path, const std::string& token = kToken, const std::string& host = "127.0.0.1:9000") {
    HttpRequest r;
    r.method = "GET";
    r.path = path;
    if (!host.empty()) r.headers["host"] = host;
    if (!token.empty()) r.headers["authorization"] = "Bearer " + token;
    return r;
}

ApiConfig makeCfg() {
    ApiConfig c;
    c.token = kToken;
    c.port = kPort;
    c.currentYear = 2026;
    return c;
}

const char* kGoodScanPath =
#ifdef _WIN32
    "C:\\Users";
#else
    "/home";
#endif

void testJsonChecker() {
    check(validJson("{\"a\":[1,2.5,-3e2,true,false,null,\"x\\n\\u00e9\"],\"b\":{}}"), "checker accepts valid JSON");
    check(!validJson("{\"a\":1,}"), "checker rejects trailing comma");
    check(!validJson("{\"a\":}"), "checker rejects missing value");
    check(!validJson("[1 2]"), "checker rejects missing comma");
    check(!validJson("\"unterminated"), "checker rejects unterminated string");
    check(!validJson("{'a':1}"), "checker rejects single quotes");
    check(!validJson("01"), "checker rejects leading zero");
    check(!validJson("NaN"), "checker rejects NaN");
    check(!validJson("{\"a\":1} x"), "checker rejects trailing text");
}

void testEndpointsAndSchema() {
    DemoDataSource demo(1800000000LL);
    ApiService api(demo, makeCfg());

    const char* paths[] = {"/api/health", "/api/device", "/api/assessment", "/api/live", "/api/processes",
                           "/api/disks", "/api/audit", "/api/catalog", "/api/report"};
    for (const char* p : paths) {
        const HttpResponse r = api.handle(makeReq(p));
        check(r.status == 200, "endpoint answers 200");
        check(validJson(r.body), "endpoint body is valid JSON");
        check(contains(r.body, "\"schemaVersion\":1"), "endpoint body carries schemaVersion");
    }
    HttpRequest scan = makeReq("/api/scan");
    scan.query["path"] = kGoodScanPath;
    scan.query["depth"] = "2";
    const HttpResponse sr = api.handle(scan);
    check(sr.status == 200 && validJson(sr.body) && contains(sr.body, "\"folders\"") && contains(sr.body, "\"children\""),
          "scan with depth=2 works and returns nested children");
    const HttpResponse sd = api.handle(makeReq("/api/scan"));
    check(sd.status == 200 && validJson(sd.body), "scan without a path uses the system drive default");

    const HttpResponse root = api.handle(makeReq("/", "", "127.0.0.1:9000"));
    check(root.status == 200 && contains(root.contentType, "text/plain"), "root page needs no token");

    const HttpResponse rep = api.handle(makeReq("/api/report"));
    for (const char* key : {"\"device\"", "\"assessment\"", "\"live\"", "\"diagnosis\"", "\"topByRam\"", "\"topByCpu\"",
                            "\"restrictedProcesses\"", "\"generatedAt\"", "\"dataSource\":\"demo\"", "\"code\":\"ram.pressure\"",
                            "\"audit\"", "\"volumes\""}) {
        check(contains(rep.body, key), "report contains the field the front end needs");
    }
    check(contains(rep.body, "\"liveUsed\":true"), "report assessment used the live data");
    const std::string liveBody = api.handle(makeReq("/api/live")).body;
    check(contains(liveBody, "\"history\":[{\"t\":") && contains(liveBody, "\"events\":["), "live returns history and events");
}

void testAuthentication() {
    DemoDataSource demo(1800000000LL);
    ApiService api(demo, makeCfg());

    for (const char* p : {"/api/device", "/api/assessment", "/api/live", "/api/processes", "/api/scan", "/api/disks", "/api/report", "/api/nothing"}) {
        const HttpResponse r = api.handle(makeReq(p, ""));
        check(r.status == 401 && validJson(r.body), "no token -> 401 (also for unknown URLs: routes are not revealed)");
    }
    const std::string good = kToken;
    check(api.handle(makeReq("/api/report", "x" + good.substr(1))).status == 401, "wrong token (same length) -> 401");
    check(api.handle(makeReq("/api/report", good.substr(0, good.size() - 1))).status == 401, "token missing its last character -> 401");
    check(api.handle(makeReq("/api/report", good + "0")).status == 401, "token with an extra character -> 401");

    HttpRequest lowerScheme = makeReq("/api/report", "");
    lowerScheme.headers["authorization"] = "bearer " + good;
    check(api.handle(lowerScheme).status == 200, "the word Bearer is case-insensitive");
    HttpRequest basic = makeReq("/api/report", "");
    basic.headers["authorization"] = "Basic " + good;
    check(api.handle(basic).status == 401, "another scheme (Basic) -> 401");
    HttpRequest empty = makeReq("/api/report", "");
    empty.headers["authorization"] = "Bearer ";
    check(api.handle(empty).status == 401, "empty Bearer value -> 401");
    HttpRequest viaQuery = makeReq("/api/report", "");
    viaQuery.query["token"] = good;
    check(api.handle(viaQuery).status == 401, "security: token in ?token= query string is rejected (401)");

    ApiConfig noToken = makeCfg();
    noToken.token = "";
    ApiService open(demo, noToken);
    check(open.handle(makeReq("/api/report", "")).status == 401, "a server with an EMPTY token never lets anyone in");
    check(open.handle(makeReq("/api/health", "")).status == 200, "health still works");
}

void testBrowserAttacks() {
    DemoDataSource demo(1800000000LL);
    ApiService api(demo, makeCfg());

    check(api.handle(makeReq("/api/report", kToken, "")).status == 400, "missing Host -> 400");
    check(api.handle(makeReq("/api/report", kToken, "evil.com")).status == 403, "foreign Host -> 403 (DNS rebinding)");
    check(api.handle(makeReq("/api/report", kToken, "evil.com:9000")).status == 403, "foreign Host with our port -> 403");
    check(api.handle(makeReq("/api/report", kToken, "127.0.0.1:9001")).status == 403, "our name but another port -> 403");
    check(api.handle(makeReq("/api/report", kToken, "127.0.0.1")).status == 403, "no port in Host -> 403");
    check(api.handle(makeReq("/api/report", kToken, "LOCALHOST:9000")).status == 200, "localhost is accepted, in any letter case");

    HttpRequest evil = makeReq("/api/report");
    evil.headers["origin"] = "https://evil.com";
    check(api.handle(evil).status == 403, "foreign Origin -> 403 (another web site)");
    evil.headers["origin"] = "null";
    check(api.handle(evil).status == 403, "Origin: null (sandboxed page / file) -> 403");
    evil.headers["origin"] = "http://127.0.0.1:9000";
    check(api.handle(evil).status == 200, "our own Origin is fine");
    evil.headers["origin"] = "http://127.0.0.1:9000.evil.com";
    check(api.handle(evil).status == 403, "Origin that only STARTS like ours -> 403");

    for (const char* m : {"POST", "PUT", "DELETE", "PATCH", "OPTIONS", "HEAD"}) {
        HttpRequest r = makeReq("/api/report");
        r.method = m;
        const HttpResponse res = api.handle(r);
        bool allow = false;
        for (const auto& h : res.headers) if (h.first == "Allow" && !h.second.empty()) allow = true;
        check(res.status == 405 && allow, "GET-only /api/report refuses other methods with 405 and Allow header");
    }
    check(api.handle(makeReq("/api/simulate")).status == 405, "POST-only /api/simulate refuses GET -> 405");
    check(api.handle(makeReq("/api/processes/trim")).status == 405, "POST-only /api/processes/trim refuses GET -> 405");

    HttpRequest wrongCt = makeReq("/api/simulate");
    wrongCt.method = "POST";
    wrongCt.headers["content-type"] = "text/plain";
    wrongCt.body = "{}";
    check(api.handle(wrongCt).status == 415, "POST with non-JSON Content-Type -> 415 (CSRF defence)");

    HttpRequest postEvil = makeReq("/api/simulate");
    postEvil.method = "POST";
    postEvil.headers["content-type"] = "application/json";
    postEvil.headers["origin"] = "https://evil.com";
    postEvil.body = "{}";
    check(api.handle(postEvil).status == 403, "POST from foreign Origin -> 403");
}

void testInputValidation() {
    DemoDataSource demo(1800000000LL);
    ApiService api(demo, makeCfg());

    HttpRequest r = makeReq("/api/assessment");
    r.query["usecase"] = "hacker";
    check(api.handle(r).status == 400, "unknown usecase -> 400");
    r.query["usecase"] = "gaming";
    const HttpResponse g = api.handle(r);
    check(g.status == 200 && contains(g.body, "Gaming"), "usecase=gaming is honoured");

    for (const char* bad : {"abc", "-5", "1.5", "", "99999999999", "1 OR 1=1"}) {
        HttpRequest p = makeReq("/api/processes");
        p.query["limit"] = bad;
        check(api.handle(p).status == 400, "bad limit -> 400");
    }
    for (const char* ok : {"0", "1", "50", "1000"}) {
        HttpRequest p = makeReq("/api/processes");
        p.query["limit"] = ok;
        check(api.handle(p).status == 200, "numeric limit is clamped, not refused");
    }
    HttpRequest p = makeReq("/api/processes");
    p.query["limit"] = "3";
    const HttpResponse pr = api.handle(p);
    check(pr.status == 200 && validJson(pr.body), "limit=3 answers");

    std::string why;
    check(!ApiService::isAllowedScanPath("", why), "scan path: empty refused");
    check(!ApiService::isAllowedScanPath("\\\\evil\\share", why), "scan path: UNC refused");
    check(!ApiService::isAllowedScanPath("//evil/share", why), "scan path: // refused");
    check(!ApiService::isAllowedScanPath("\\\\?\\C:\\", why), "scan path: device path refused");
    check(!ApiService::isAllowedScanPath("C:\\Users\\..\\Windows", why), "scan path: .. refused (backslash)");
    check(!ApiService::isAllowedScanPath("/home/../etc", why), "scan path: .. refused (slash)");
    check(!ApiService::isAllowedScanPath("Users", why), "scan path: relative refused");
    check(!ApiService::isAllowedScanPath(std::string("C:\\a\nb"), why), "scan path: control characters refused");
    check(!ApiService::isAllowedScanPath(std::string(2000, 'a'), why), "scan path: very long refused");
    check(ApiService::isAllowedScanPath(kGoodScanPath, why), "scan path: a normal absolute path is accepted");
#ifdef _WIN32
    check(ApiService::isAllowedScanPath("C:\\Users\\..hidden", why), "scan path: a folder merely NAMED ..hidden is not a parent-directory jump");
    check(!ApiService::isAllowedScanPath("C:\\Users\\CON", why), "scan path: reserved device name CON refused");
    check(!ApiService::isAllowedScanPath("C:\\Users\\nul.txt", why), "scan path: reserved device name nul.txt refused");
    check(!ApiService::isAllowedScanPath("C:\\Users\\file.txt:ads", why), "scan path: alternate data stream refused");
    check(!ApiService::isAllowedScanPath("C:\\Users\\trailing ", why), "scan path: trailing space refused");
#else
    check(ApiService::isAllowedScanPath("/home/..hidden", why), "scan path: a folder merely NAMED ..hidden is not a parent-directory jump");
#endif

    // POST /api/simulate and POST /api/processes/trim validation & success.
    HttpRequest simReq = makeReq("/api/simulate");
    simReq.method = "POST";
    simReq.headers["content-type"] = "application/json";
    simReq.body = "{bad json";
    check(api.handle(simReq).status == 400 && validJson(api.handle(simReq).body), "simulate: malformed JSON -> 400");
    simReq.body = "{\"useCase\":\"gaming\",\"gpuName\":\"NVIDIA GeForce RTX 4060\",\"ramGB\":32,\"currencyCode\":\"EGP\",\"usdToLocalRate\":50}";
    const HttpResponse simRes = api.handle(simReq);
    check(simRes.status == 200 && validJson(simRes.body) && contains(simRes.body, "\"estimatedCostMinLocal\":"),
          "simulate: valid JSON returns simulation result");

    HttpRequest trimReq = makeReq("/api/processes/trim");
    trimReq.method = "POST";
    trimReq.headers["content-type"] = "application/json";
    trimReq.body = "{}";
    check(api.handle(trimReq).status == 400, "trim: missing target -> 400");
    trimReq.body = "{\"processName\":\"chrome.exe\"}";
    const HttpResponse trimRes = api.handle(trimReq);
    check(trimRes.status == 200 && validJson(trimRes.body) && contains(trimRes.body, "\"freedMB\":430.0"),
          "trim: valid processName returns trim summary");

    HttpRequest unc = makeReq("/api/scan");
    unc.query["path"] = "\\\\evil\\share";
    const HttpResponse u = api.handle(unc);
    check(u.status == 400 && validJson(u.body), "scan endpoint refuses a UNC path");

    const std::string nasty = "quote\" backslash\\ newline\n tab\t <script> \x01";
    check(validJson(ApiService::errorJson("code", nasty)), "error messages are always valid JSON, whatever they contain");
}

void testRobustness() {
    ThrowingSource bad;
    ApiService api(bad, makeCfg());
    const HttpResponse r = api.handle(makeReq("/api/device"));
    check(r.status == 500 && validJson(r.body), "a failing data source gives 500 with valid JSON");
    check(!contains(r.body, "private") && !contains(r.body, "secret"), "internal error details are never sent to the client");
    check(api.handle(makeReq("/api/health")).status == 200, "health still works while the data source is broken");

    DemoDataSource demo(1800000000LL);
    ApiService ok(demo, makeCfg());
    for (const HttpResponse& res : {ok.handle(makeReq("/api/report")), ok.handle(makeReq("/api/report", "")),
                                    ok.handle(makeReq("/api/report", kToken, "evil.com"))}) {
        bool noStore = false, nosniff = false;
        for (const auto& h : res.headers) {
            if (h.first == "Cache-Control" && h.second == "no-store") noStore = true;
            if (h.first == "X-Content-Type-Options" && h.second == "nosniff") nosniff = true;
        }
        check(noStore && nosniff, "security headers are on every answer, errors included");
    }

    FewSamplesSource few;
    ApiService fewApi(few, makeCfg());
    check(contains(fewApi.handle(makeReq("/api/assessment")).body, "\"liveUsed\":false"),
          "fewer than 5 averaged readings: live data is NOT used (one spike must not decide)");
    check(contains(ok.handle(makeReq("/api/assessment")).body, "\"liveUsed\":true"), "enough readings: live data is used");

    // Only one folder scan at a time.
    SlowScanSource slow;
    ApiService slowApi(slow, makeCfg());
    HttpRequest scan = makeReq("/api/scan");
    scan.query["path"] = kGoodScanPath;
    std::thread first([&] { slowApi.handle(scan); });
    slow.started.get_future().wait();
    const HttpResponse second = slowApi.handle(scan);
    check(second.status == 429 && validJson(second.body), "a second scan while one is running -> 429 busy");
    slow.release.set_value();
    first.join();
    const HttpResponse third = slowApi.handle(scan);
    check(third.status == 200 && validJson(third.body), "after the first scan finished, scanning works again");
}

void testDataLayerAndToken() {
    std::vector<LiveSample> s(3);
    s[0].stats.cpuPercent = 10; s[1].stats.cpuPercent = 20; s[2].stats.cpuPercent = 30;
    int used = 0;
    check(averageLive(s, 2, &used).cpuPercent == 25.0 && used == 2, "averageLive: average of the last 2 samples");
    check(averageLive(s, 99, &used).cpuPercent == 20.0 && used == 3, "averageLive: a bigger window uses every sample");
    check(averageLive({}, 5, &used).cpuPercent == 0.0 && used == 0, "averageLive: no samples, no crash");

    DemoDataSource demo(1800000000LL);
    const LiveView v = demo.live();
    check(v.available && v.history.size() == 120 && v.averagedSamples == 30, "demo: 120 history points, 30-sample average");
    check(v.history.front().unixTime < v.history.back().unixTime, "demo: history is oldest first");
    check(demo.live().latest.ramPercent == v.latest.ramPercent, "demo with a fixed time is repeatable");

    const std::string t1 = randomHexToken(16), t2 = randomHexToken(16);
    bool hex = true;
    for (char c : t1) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) hex = false;
    check(t1.size() == 32 && hex, "token: 32 hex characters (128 bits)");
    check(t1 != t2, "token: two tokens differ");
}

std::string bodyOf(const std::string& raw) {
    const std::size_t p = raw.find("\r\n\r\n");
    return p == std::string::npos ? "" : raw.substr(p + 4);
}

void testRealSockets() {
    DemoDataSource demo(1800000000LL);
    ApiConfig cfg = makeCfg();
    ApiService api(demo, cfg);
    HttpServer::Options so;
    so.port = 0;               // any free port
    so.ioTimeoutMs = 400;      // keep the slow-client test fast
    HttpServer server([&api](const HttpRequest& r) { return api.handle(r); }, so);
    std::string err;
    check(server.listen(err), "server: listens on a free port");
    api.setPort(server.port());
    server.startAccepting();
    const int port = server.port();
    const std::string host = "127.0.0.1:" + std::to_string(port);
    const std::string auth = std::string("Authorization: Bearer ") + kToken + "\r\n";

    const std::string health = HttpServer::rawRequest(port, "GET /api/health HTTP/1.1\r\nHost: " + host + "\r\n\r\n");
    check(contains(health, "HTTP/1.1 200 OK") && contains(bodyOf(health), "\"ok\":true"), "socket: health answers 200");

    const std::string rep = HttpServer::rawRequest(port, "GET /api/report?usecase=office HTTP/1.1\r\nHost: " + host + "\r\n" + auth + "\r\n");
    check(contains(rep, "HTTP/1.1 200 OK") && validJson(bodyOf(rep)), "socket: report is complete, valid JSON");
    const std::size_t cl = rep.find("Content-Length: ");
    check(cl != std::string::npos && std::stoul(rep.substr(cl + 16)) == bodyOf(rep).size(), "socket: Content-Length matches the body");

    check(contains(HttpServer::rawRequest(port, "GET /api/report HTTP/1.1\r\nHost: " + host + "\r\n\r\n"), "401"), "socket: no token -> 401");
    check(contains(HttpServer::rawRequest(port, "GET /api/report HTTP/1.1\r\nHost: evil.com\r\n" + auth + "\r\n"), "403"), "socket: foreign Host -> 403");
    check(contains(HttpServer::rawRequest(port, "GET /api/health%00 HTTP/1.1\r\nHost: " + host + "\r\n\r\n"), "400"), "socket: encoded NUL -> 400");
    check(contains(HttpServer::rawRequest(port, "POST /api/report HTTP/1.1\r\nHost: " + host + "\r\n" + auth + "\r\n"), "405"), "socket: POST -> 405");

    check(contains(HttpServer::rawRequest(port, "\x01\x02garbage\r\n\r\n"), "400"), "socket: random bytes -> 400");
    check(contains(HttpServer::rawRequest(port, "GET / HTTP/2\r\nHost: " + host + "\r\n\r\n"), "400"), "socket: unsupported HTTP version -> 400");
    check(contains(HttpServer::rawRequest(port, "GET /api/health HTTP/1.1\r\nHost: " + host + "\r\nHost: evil.com\r\n\r\n"), "400"), "socket: two Host headers -> 400");
    check(contains(HttpServer::rawRequest(port, "GET /api/health HTTP/1.1\r\nHost: " + host + "\r\nContent-Length: 5\r\n\r\nhello"), "400"), "socket: a request body -> 400");
    check(contains(HttpServer::rawRequest(port, "GET /api/health HTTP/1.1\r\nHost: " + host + "\r\nTransfer-Encoding: chunked\r\n\r\n"), "400"), "socket: chunked body -> 400");
    check(contains(HttpServer::rawRequest(port, "GET /api/health HTTP/1.1\r\nHost: " + host + "\r\nX: " + std::string(70000, 'A') + "\r\n\r\n"), "431"), "socket: 70 KB of headers -> 431");
    check(contains(HttpServer::rawRequest(port, "GET /api/health HTTP/1.1\r\nHost:"), "408"), "socket: a client that stops mid-request -> 408");

    const std::string simBody = "{\"useCase\":\"gaming\",\"ramGB\":32}";
    const std::string postSim = HttpServer::rawRequest(
        port, "POST /api/simulate HTTP/1.1\r\nHost: " + host + "\r\n" + auth +
                  "Content-Type: application/json\r\nContent-Length: " + std::to_string(simBody.size()) + "\r\n\r\n" + simBody);
    check(contains(postSim, "HTTP/1.1 200 OK") && validJson(bodyOf(postSim)) && contains(bodyOf(postSim), "\"simulation\":"),
          "socket: POST /api/simulate with JSON body works");
    check(contains(HttpServer::rawRequest(
                       port, "POST /api/simulate HTTP/1.1\r\nHost: " + host + "\r\n" + auth +
                                 "Content-Type: application/json\r\nContent-Length: 999999\r\n\r\n{}"),
                   "413"),
          "socket: oversized POST body -> 413");

    // Bound to 127.0.0.1 ONLY: another loopback address (127.0.0.2) must not reach it. A server that
    // listened on every network card (0.0.0.0) would answer here, and so it would to the whole network.
    check(HttpServer::rawRequest(port, "GET /api/health HTTP/1.1\r\nHost: " + host + "\r\n\r\n", 500, "127.0.0.2").empty(),
          "socket: not reachable through any address except 127.0.0.1 (loopback only)");

    // The server survives all of that.
    check(contains(HttpServer::rawRequest(port, "GET /api/health HTTP/1.1\r\nHost: " + host + "\r\n\r\n"), "200 OK"), "socket: still serving after all the abuse");

    HttpServer second([&api](const HttpRequest& r) { return api.handle(r); }, HttpServer::Options{port, 8192, 400, 8});
    std::string err2;
    check(!second.listen(err2) && contains(err2, "already in use"), "socket: a second server on the same port is refused with a clear message");

    server.stop();
    server.stop();   // calling it twice is harmless
    check(HttpServer::rawRequest(port, "GET /api/health HTTP/1.1\r\nHost: " + host + "\r\n\r\n", 500).empty(), "socket: after stop() nobody can connect");
}

}  // namespace

int runApiTests() {
    g_checks = 0;
    g_failures = 0;
    testJsonChecker();
    testEndpointsAndSchema();
    testAuthentication();
    testBrowserAttacks();
    testInputValidation();
    testRobustness();
    testDataLayerAndToken();
    testRealSockets();
    std::cout << (g_checks - g_failures) << "/" << g_checks << " API checks passed\n";
    return g_failures;
}
