#include "api_service.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <sstream>

#include "analyzer.h"
#include "diagnosis.h"
#include "json_report.h"

namespace {

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

// Compares without stopping at the first difference, so the time taken does not leak how much of a guess was right.
bool constantTimeEquals(const std::string& a, const std::string& b) {
    unsigned diff = (a.size() != b.size()) ? 1u : 0u;
    const std::size_t n = std::max(a.size(), b.size());
    for (std::size_t i = 0; i < n; ++i) {
        const unsigned char x = i < a.size() ? static_cast<unsigned char>(a[i]) : 0;
        const unsigned char y = i < b.size() ? static_cast<unsigned char>(b[i]) : 0;
        diff |= static_cast<unsigned>(x ^ y);
    }
    return diff == 0;
}

HttpResponse jsonResponse(int status, std::string body) {
    HttpResponse r;
    r.status = status;
    r.body = std::move(body);
    return r;
}

HttpResponse errorResponse(int status, const std::string& code, const std::string& message) {
    return jsonResponse(status, ApiService::errorJson(code, message));
}

// {"schemaVersion":1,"generatedAt":"...  (the caller appends ,"field":value} )
std::string envelopeStart() {
    return std::string("{\"schemaVersion\":") + std::to_string(kSchemaVersion) + ",\"generatedAt\":\"" +
           isoTimeUtc(static_cast<long long>(std::time(nullptr))) + "\"";
}

std::string liveSampleJson(const LiveSample& s) {
    return "{\"t\":" + std::to_string(s.unixTime) + ",\"cpuPercent\":" + jsonNumber(s.stats.cpuPercent) +
           ",\"ramPercent\":" + jsonNumber(s.stats.ramPercent) + ",\"ramUsedGB\":" + jsonNumber(s.stats.ramUsedGB, 2) +
           ",\"diskUsedPercent\":" + jsonNumber(s.stats.diskUsedPercent) + ",\"downKBps\":" + jsonNumber(s.stats.downKBps) +
           ",\"upKBps\":" + jsonNumber(s.stats.upKBps) + "}";
}

// Reads an optional whole-number query parameter. Absent -> `def`; not a number -> false; out of range -> clamped.
bool intParam(const HttpRequest& req, const char* name, int lo, int hi, int def, int& out) {
    const auto it = req.query.find(name);
    if (it == req.query.end()) { out = def; return true; }
    const std::string& v = it->second;
    if (v.empty() || v.size() > 9) return false;
    for (char c : v) if (c < '0' || c > '9') return false;
    out = std::clamp(static_cast<int>(std::strtol(v.c_str(), nullptr, 10)), lo, hi);
    return true;
}

bool useCaseParam(const HttpRequest& req, UseCase& out) {
    out = UseCase::Auto;
    const auto it = req.query.find("usecase");
    return it == req.query.end() || parseUseCase(it->second, out);
}

bool isReservedWindowsName(const std::string& seg) {
    if (seg.empty()) return false;
    const std::size_t dot = seg.find('.');
    const std::string base = lower(dot == std::string::npos ? seg : seg.substr(0, dot));
    static const char* const kReserved[] = {
        "con", "prn", "aux", "nul",
        "com1", "com2", "com3", "com4", "com5", "com6", "com7", "com8", "com9",
        "lpt1", "lpt2", "lpt3", "lpt4", "lpt5", "lpt6", "lpt7", "lpt8", "lpt9"
    };
    for (const char* r : kReserved) {
        if (base == r) return true;
    }
    return false;
}

// Strict flat-object JSON parser for small POST payloads (no external JSON dependency).
struct JsonFlatValue {
    enum Kind { Str, Num, Bool, Null } kind = Null;
    std::string str;
    double num = 0.0;
    bool boolean = false;
};

bool parseFlatJsonObject(const std::string& body, std::map<std::string, JsonFlatValue>& out, std::string& err) {
    out.clear();
    std::size_t pos = 0;
    auto ws = [&] {
        while (pos < body.size() && (body[pos] == ' ' || body[pos] == '\t' || body[pos] == '\r' || body[pos] == '\n')) ++pos;
    };
    auto parseStr = [&](std::string& s) -> bool {
        if (pos >= body.size() || body[pos] != '"') return false;
        ++pos;
        s.clear();
        while (pos < body.size()) {
            const unsigned char c = static_cast<unsigned char>(body[pos++]);
            if (c == '"') return true;
            if (c < 0x20) return false;
            if (c == '\\') {
                if (pos >= body.size()) return false;
                const char e = body[pos++];
                switch (e) {
                    case '"': s.push_back('"'); break;
                    case '\\': s.push_back('\\'); break;
                    case '/': s.push_back('/'); break;
                    case 'b': s.push_back('\b'); break;
                    case 'f': s.push_back('\f'); break;
                    case 'n': s.push_back('\n'); break;
                    case 'r': s.push_back('\r'); break;
                    case 't': s.push_back('\t'); break;
                    default: return false;
                }
            } else {
                s.push_back(static_cast<char>(c));
            }
        }
        return false;
    };

    ws();
    if (pos >= body.size() || body[pos] != '{') { err = "Request body must be a JSON object."; return false; }
    ++pos;
    ws();
    if (pos < body.size() && body[pos] == '}') {
        ++pos; ws();
        if (pos != body.size()) { err = "Trailing data after JSON object."; return false; }
        return true;
    }

    int fields = 0;
    while (true) {
        if (++fields > 64) { err = "Too many JSON fields."; return false; }
        ws();
        std::string key;
        if (!parseStr(key)) { err = "Expected JSON field name."; return false; }
        ws();
        if (pos >= body.size() || body[pos++] != ':') { err = "Expected ':' after JSON key."; return false; }
        ws();
        if (pos >= body.size()) { err = "Expected JSON value."; return false; }

        JsonFlatValue val;
        const char ch = body[pos];
        if (ch == '"') {
            val.kind = JsonFlatValue::Str;
            if (!parseStr(val.str)) { err = "Malformed JSON string."; return false; }
        } else if (body.compare(pos, 4, "true") == 0) {
            val.kind = JsonFlatValue::Bool; val.boolean = true; pos += 4;
        } else if (body.compare(pos, 5, "false") == 0) {
            val.kind = JsonFlatValue::Bool; val.boolean = false; pos += 5;
        } else if (body.compare(pos, 4, "null") == 0) {
            val.kind = JsonFlatValue::Null; pos += 4;
        } else if (ch == '-' || (ch >= '0' && ch <= '9')) {
            const char* start = body.c_str() + pos;
            char* endPtr = nullptr;
            const double d = std::strtod(start, &endPtr);
            if (endPtr == start || !std::isfinite(d)) { err = "Malformed JSON number."; return false; }
            val.kind = JsonFlatValue::Num;
            val.num = d;
            pos = static_cast<std::size_t>(endPtr - body.c_str());
        } else {
            err = "Nested objects/arrays are not supported here.";
            return false;
        }

        out[key] = std::move(val);
        ws();
        if (pos >= body.size()) { err = "Unterminated JSON object."; return false; }
        if (body[pos] == ',') { ++pos; continue; }
        if (body[pos] == '}') { ++pos; break; }
        err = "Expected ',' or '}' in JSON object.";
        return false;
    }
    ws();
    if (pos != body.size()) { err = "Trailing data after JSON object."; return false; }
    return true;
}

}  // namespace

ApiService::ApiService(IDataSource& source, ApiConfig config)
    : source_(source), config_(std::move(config)), port_(config_.port) {}

std::string ApiService::errorJson(const std::string& code, const std::string& message) {
    return std::string("{\"schemaVersion\":") + std::to_string(kSchemaVersion) + ",\"error\":{\"code\":\"" +
           jsonEscape(code) + "\",\"message\":\"" + jsonEscape(message) + "\"}}";
}

int ApiService::year() const {
    if (config_.currentYear > 0) return config_.currentYear;
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    return tm.tm_year + 1900;
}

bool ApiService::hostAllowed(const std::string& host) const {
    // DNS-rebinding defence: a web page can make "evil.com" point at 127.0.0.1, but the browser
    // still sends "Host: evil.com". Only our own names are accepted.
    const std::string h = lower(host);
    const std::string p = std::to_string(port_.load());
    return h == "127.0.0.1:" + p || h == "localhost:" + p;
}

bool ApiService::originAllowed(const std::string& origin) const {
    const std::string o = lower(origin);
    const std::string p = std::to_string(port_.load());
    return o == "http://127.0.0.1:" + p || o == "http://localhost:" + p;
}

bool ApiService::tokenOk(const HttpRequest& req) const {
    std::string given;
    if (const std::string* auth = req.header("authorization")) {
        static const std::string kPrefix = "bearer ";
        if (auth->size() > kPrefix.size() && lower(auth->substr(0, kPrefix.size())) == kPrefix) {
            given = auth->substr(kPrefix.size());
        }
    }
    // Security: do not accept ?token= in query strings (leaks in logs/history).
    return !given.empty() && !config_.token.empty() && constantTimeEquals(given, config_.token);
}

bool ApiService::isAllowedScanPath(const std::string& path, std::string& whyNot) {
    if (path.empty() || path.size() > 1024) { whyNot = "The path is empty or too long."; return false; }
    for (char c : path) {
        if (static_cast<unsigned char>(c) < 0x20 || c == 0x7F) { whyNot = "The path contains control characters."; return false; }
    }
    if (path.compare(0, 2, "\\\\") == 0 || path.compare(0, 2, "//") == 0) {
        whyNot = "Network and device paths are not allowed.";
        return false;
    }
#ifdef _WIN32
    const bool absolute = path.size() >= 3 && std::isalpha(static_cast<unsigned char>(path[0])) && path[1] == ':' &&
                          (path[2] == '\\' || path[2] == '/');
    if (!absolute) { whyNot = "Use a full path such as C:\\Users."; return false; }
    if (path.find(':', 2) != std::string::npos) {
        whyNot = "Alternate data streams are not allowed.";
        return false;
    }
#else
    if (path[0] != '/') { whyNot = "Use a full path starting with /."; return false; }
#endif
    std::size_t start = 0;
    while (start <= path.size()) {
        std::size_t end = path.find_first_of("/\\", start);
        if (end == std::string::npos) end = path.size();
        const std::string seg = path.substr(start, end - start);
        if (seg == ".." || seg == ".") { whyNot = "Relative path segments are not allowed."; return false; }
#ifdef _WIN32
        if (!seg.empty() && (seg.back() == ' ' || (seg.back() == '.' && !(seg.size() == 2 && seg[1] == ':'))) ) {
            whyNot = "Trailing spaces or dots in path segments are not allowed.";
            return false;
        }
        if (isReservedWindowsName(seg)) {
            whyNot = "Reserved device names are not allowed.";
            return false;
        }
#endif
        start = end + 1;
    }
    return true;
}

HttpResponse ApiService::handle(const HttpRequest& req) {
    HttpResponse res;
    try {
        const std::string* host = req.header("host");
        if (!host) {
            res = errorResponse(400, "bad_request", "The Host header is missing.");
        } else if (!hostAllowed(*host)) {
            res = errorResponse(403, "forbidden_host", "This server only answers to 127.0.0.1 and localhost.");
        } else if (const std::string* origin = req.header("origin"); origin && !originAllowed(*origin)) {
            res = errorResponse(403, "forbidden_origin", "Requests from other web sites are not allowed.");
        } else if (req.method != "GET" && req.method != "POST") {
            res = errorResponse(405, "method_not_allowed", "Only GET and POST are supported.");
            res.headers.push_back({"Allow", "GET, POST"});
        } else {
            res = route(req);
        }
    } catch (const std::exception&) {
        res = errorResponse(500, "internal_error", "Something went wrong while reading the data.");
    } catch (...) {
        res = errorResponse(500, "internal_error", "Something went wrong while reading the data.");
    }
    // Safe defaults for every answer.
    res.headers.push_back({"Cache-Control", "no-store"});
    res.headers.push_back({"X-Content-Type-Options", "nosniff"});
    res.headers.push_back({"Referrer-Policy", "no-referrer"});
    res.headers.push_back({"Cross-Origin-Resource-Policy", "same-origin"});
    res.headers.push_back({"Content-Security-Policy", "default-src 'none'; frame-ancestors 'none'"});
    return res;
}

HttpResponse ApiService::route(const HttpRequest& req) {
    const std::string& p = req.path;

    if (p == "/") {
        if (req.method != "GET") {
            HttpResponse r = errorResponse(405, "method_not_allowed", "Only GET is supported for this URL.");
            r.headers.push_back({"Allow", "GET"});
            return r;
        }
        HttpResponse r;
        r.contentType = "text/plain; charset=utf-8";
        r.body = "SystemMonitor local API. Try /api/health\n";
        return r;
    }
    if (p == "/api/health") {   // the only URL that needs no token: the page uses it to see "is the program running?"
        if (req.method != "GET") {
            HttpResponse r = errorResponse(405, "method_not_allowed", "Only GET is supported for /api/health.");
            r.headers.push_back({"Allow", "GET"});
            return r;
        }
        return jsonResponse(200, envelopeStart() + ",\"ok\":true,\"dataSource\":\"" + jsonEscape(source_.name()) + "\"}");
    }
    if (p.compare(0, 5, "/api/") != 0) {
        return errorResponse(404, "not_found", "No such page.");
    }
    if (!tokenOk(req)) {   // checked BEFORE we reveal which /api/ URLs exist
        HttpResponse r = errorResponse(401, "unauthorized", "A valid Bearer token is required.");
        r.headers.push_back({"WWW-Authenticate", "Bearer"});
        return r;
    }

    if (p == "/api/simulate" || p == "/api/processes/trim") {
        if (req.method != "POST") {
            HttpResponse r = errorResponse(405, "method_not_allowed", "Use POST with application/json.");
            r.headers.push_back({"Allow", "POST"});
            return r;
        }
        const std::string* ct = req.header("content-type");
        const std::string ctLow = ct ? lower(*ct) : std::string();
        if (ctLow.compare(0, 16, "application/json") != 0) {
            return errorResponse(415, "unsupported_media_type", "Content-Type must be application/json.");
        }
        if (p == "/api/simulate") return handleSimulate(req);
        return handleTrimProcess(req);
    }

    if (p == "/api/device" || p == "/api/assessment" || p == "/api/live" || p == "/api/processes" ||
        p == "/api/scan" || p == "/api/disks" || p == "/api/audit" || p == "/api/catalog" || p == "/api/report") {
        if (req.method != "GET") {
            HttpResponse r = errorResponse(405, "method_not_allowed", "Only GET is supported for this endpoint.");
            r.headers.push_back({"Allow", "GET"});
            return r;
        }
        if (p == "/api/device") return handleDevice();
        if (p == "/api/assessment") return handleAssessment(req);
        if (p == "/api/live") return handleLive();
        if (p == "/api/processes") return handleProcesses(req);
        if (p == "/api/scan") return handleScan(req);
        if (p == "/api/disks") return handleDisks();
        if (p == "/api/audit") return handleAudit();
        if (p == "/api/catalog") return handleCatalog();
        if (p == "/api/report") return handleReport(req);
    }
    return errorResponse(404, "not_found", "No such API endpoint.");
}

HttpResponse ApiService::handleDevice() {
    return jsonResponse(200, envelopeStart() + ",\"device\":" + toJson(source_.hardware()) + "}");
}

HttpResponse ApiService::handleAssessment(const HttpRequest& req) {
    UseCase uc;
    if (!useCaseParam(req, uc)) return errorResponse(400, "bad_usecase", "usecase must be auto, office, gaming, creator or dev.");
    const HardwareInfo hw = source_.hardware();
    const LiveView lv = source_.live();
    // Live data counts only once it is an average of at least 5 readings (one spike must not decide).
    const LiveStats* avg = (lv.available && lv.averagedSamples >= 5) ? &lv.average : nullptr;
    const Assessment a = assess(hw, year(), uc, avg);
    return jsonResponse(200, envelopeStart() + ",\"assessment\":" + toJson(a) + "}");
}

HttpResponse ApiService::handleLive() {
    const LiveView lv = source_.live();
    std::ostringstream o;
    o << envelopeStart() << ",\"live\":{\"available\":" << (lv.available ? "true" : "false")
      << ",\"latest\":" << toJson(lv.latest) << ",\"average\":" << toJson(lv.average)
      << ",\"averagedSamples\":" << lv.averagedSamples << ",\"history\":[";
    for (std::size_t i = 0; i < lv.history.size(); ++i) {
        if (i) o << ",";
        o << liveSampleJson(lv.history[i]);
    }
    o << "],\"events\":[";
    for (std::size_t i = 0; i < lv.events.size(); ++i) {
        const AnomalyEvent& ev = lv.events[i];
        if (i) o << ",";
        o << "{\"t\":" << ev.unixTime << ",\"kind\":\"" << jsonEscape(ev.kind)
          << "\",\"value\":" << jsonNumber(ev.value) << ",\"culprit\":\"" << jsonEscape(ev.culprit)
          << "\",\"detail\":\"" << jsonEscape(ev.detail) << "\"}";
    }
    o << "]}}";
    return jsonResponse(200, o.str());
}

HttpResponse ApiService::handleProcesses(const HttpRequest& req) {
    int limit = 10;
    if (!intParam(req, "limit", 1, 50, 10, limit)) return errorResponse(400, "bad_limit", "limit must be a whole number from 1 to 50.");
    const ProcessView pv = source_.processes(static_cast<std::size_t>(limit));
    std::ostringstream o;
    o << envelopeStart() << ",\"processes\":{\"available\":" << (pv.available ? "true" : "false")
      << ",\"topByRam\":" << toJson(pv.topByRam) << ",\"topByCpu\":" << toJson(pv.topByCpu)
      << ",\"averagedSamples\":" << pv.averagedSamples << ",\"elevated\":" << (pv.elevated ? "true" : "false")
      << ",\"restrictedProcesses\":" << pv.restrictedProcesses << "}}";
    return jsonResponse(200, o.str());
}

HttpResponse ApiService::handleDisks() {
    const DiskHealthView dv = source_.diskHealth();
    return jsonResponse(200, envelopeStart() + ",\"disks\":{\"available\":" + (dv.available ? "true" : "false") +
                                 ",\"items\":" + toJson(dv.disks) + "}}");
}

HttpResponse ApiService::handleScan(const HttpRequest& req) {
    int top = 10;
    if (!intParam(req, "top", 1, 50, 10, top)) return errorResponse(400, "bad_top", "top must be a whole number from 1 to 50.");
    int depth = 1;
    if (!intParam(req, "depth", 1, 3, 1, depth)) return errorResponse(400, "bad_depth", "depth must be 1, 2 or 3.");
    std::string path;
    const auto it = req.query.find("path");
    if (it != req.query.end()) {
        path = it->second;
        std::string why;
        if (!isAllowedScanPath(path, why)) return errorResponse(400, "bad_path", why);
    } else {
        path = source_.hardware().systemDrive + "\\Users";   // chosen by us, not by the caller
    }
    std::unique_lock<std::mutex> lock(scanMutex_, std::try_to_lock);
    if (!lock.owns_lock()) return errorResponse(429, "busy", "A folder scan is already running. Try again in a few seconds.");
    const ScanResult r = source_.scanTree(path, static_cast<std::size_t>(top), config_.maxScanSeconds, depth);
    if (!r.error.empty()) return errorResponse(404, "scan_failed", r.error);
    return jsonResponse(200, envelopeStart() + ",\"scan\":" + toJson(r) + "}");
}

HttpResponse ApiService::handleAudit() {
    return jsonResponse(200, envelopeStart() + ",\"audit\":" + toJson(source_.audit()) + "}");
}

HttpResponse ApiService::handleCatalog() {
    return jsonResponse(200, envelopeStart() + ",\"catalog\":" + toJson(hardwareCatalog()) + "}");
}

HttpResponse ApiService::handleSimulate(const HttpRequest& req) {
    std::map<std::string, JsonFlatValue> fields;
    std::string parseErr;
    if (!parseFlatJsonObject(req.body, fields, parseErr)) {
        return errorResponse(400, "bad_json", parseErr);
    }

    SimulationInput sim;
    if (const auto it = fields.find("useCase"); it != fields.end() && it->second.kind == JsonFlatValue::Str) {
        if (!parseUseCase(it->second.str, sim.useCase)) {
            return errorResponse(400, "bad_usecase", "useCase must be auto, office, gaming, creator or dev.");
        }
    }
    if (const auto it = fields.find("cpuName"); it != fields.end() && it->second.kind == JsonFlatValue::Str) {
        if (it->second.str.size() > 160) return errorResponse(400, "bad_input", "cpuName is too long.");
        sim.cpuName = it->second.str;
    }
    if (const auto it = fields.find("gpuName"); it != fields.end() && it->second.kind == JsonFlatValue::Str) {
        if (it->second.str.size() > 160) return errorResponse(400, "bad_input", "gpuName is too long.");
        sim.gpuName = it->second.str;
    }
    if (const auto it = fields.find("gpuVramGB"); it != fields.end() && it->second.kind == JsonFlatValue::Num) {
        sim.gpuVramGB = std::clamp(it->second.num, 0.0, 256.0);
    }
    if (const auto it = fields.find("ramGB"); it != fields.end() && it->second.kind == JsonFlatValue::Num) {
        sim.ramGB = std::clamp(static_cast<int>(it->second.num), 0, 512);
    }
    if (const auto it = fields.find("ramModules"); it != fields.end() && it->second.kind == JsonFlatValue::Num) {
        sim.ramModules = std::clamp(static_cast<int>(it->second.num), 0, 16);
    }
    if (const auto it = fields.find("storageType"); it != fields.end() && it->second.kind == JsonFlatValue::Str) {
        const std::string st = lower(it->second.str);
        if (st == "ssd") sim.storageType = StorageType::SSD;
        else if (st == "hdd") sim.storageType = StorageType::HDD;
        else if (!st.empty() && st != "keep") return errorResponse(400, "bad_input", "storageType must be SSD or HDD.");
    }
    if (const auto it = fields.find("diskTotalGB"); it != fields.end() && it->second.kind == JsonFlatValue::Num) {
        sim.diskTotalGB = std::clamp(it->second.num, 0.0, 65536.0);
    }
    if (const auto it = fields.find("screenWidth"); it != fields.end() && it->second.kind == JsonFlatValue::Num) {
        sim.screenWidth = std::clamp(static_cast<int>(it->second.num), 0, 16384);
    }
    if (const auto it = fields.find("screenHeight"); it != fields.end() && it->second.kind == JsonFlatValue::Num) {
        sim.screenHeight = std::clamp(static_cast<int>(it->second.num), 0, 16384);
    }
    if (const auto it = fields.find("refreshHz"); it != fields.end() && it->second.kind == JsonFlatValue::Num) {
        sim.refreshHz = std::clamp(static_cast<int>(it->second.num), 0, 1000);
    }
    if (const auto it = fields.find("currencyCode"); it != fields.end() && it->second.kind == JsonFlatValue::Str) {
        if (it->second.str.size() <= 8) sim.currencyCode = it->second.str;
    }
    if (const auto it = fields.find("usdToLocalRate"); it != fields.end() && it->second.kind == JsonFlatValue::Num) {
        sim.usdToLocalRate = std::clamp(it->second.num, 0.01, 100000.0);
    }

    const HardwareInfo hw = source_.hardware();
    const LiveView lv = source_.live();
    const LiveStats* avg = (lv.available && lv.averagedSamples >= 5) ? &lv.average : nullptr;
    const SimulationResult sr = simulateUpgrade(hw, year(), sim, avg);
    return jsonResponse(200, envelopeStart() + ",\"simulation\":" + toJson(sr) + "}");
}

HttpResponse ApiService::handleTrimProcess(const HttpRequest& req) {
    std::map<std::string, JsonFlatValue> fields;
    std::string parseErr;
    if (!parseFlatJsonObject(req.body, fields, parseErr)) {
        return errorResponse(400, "bad_json", parseErr);
    }

    std::string processName;
    std::uint32_t pid = 0;
    if (const auto it = fields.find("processName"); it != fields.end() && it->second.kind == JsonFlatValue::Str) {
        if (it->second.str.size() > 128) return errorResponse(400, "bad_input", "processName is too long.");
        processName = it->second.str;
    }
    if (const auto it = fields.find("pid"); it != fields.end() && it->second.kind == JsonFlatValue::Num) {
        if (it->second.num < 0 || it->second.num > 4294967295.0) return errorResponse(400, "bad_input", "Invalid pid.");
        pid = static_cast<std::uint32_t>(it->second.num);
    }
    if (processName.empty() && pid == 0) {
        return errorResponse(400, "bad_input", "Provide processName or pid.");
    }
    const TrimSummary ts = source_.trimProcess(processName, pid);
    return jsonResponse(200, envelopeStart() + ",\"trim\":" + toJson(ts) + "}");
}

HttpResponse ApiService::handleReport(const HttpRequest& req) {
    UseCase uc;
    if (!useCaseParam(req, uc)) return errorResponse(400, "bad_usecase", "usecase must be auto, office, gaming, creator or dev.");
    Report rep;
    rep.generatedAtUnix = static_cast<long long>(std::time(nullptr));
    rep.dataSource = source_.name();
    rep.hw = source_.hardware();
    const LiveView lv = source_.live();
    const ProcessView pv = source_.processes(10);
    const LiveStats* avg = (lv.available && lv.averagedSamples >= 5) ? &lv.average : nullptr;
    rep.assessment = assess(rep.hw, year(), uc, avg);
    rep.live = lv.average;
    rep.sampleSeconds = lv.averagedSamples;
    if (lv.available) {
        rep.diagnosis = diagnoseLive(rep.assessment, lv.average, pv.topByRam, pv.topByCpu);
    } else {
        rep.diagnosis.summary = "Live data is not available yet.";
    }
    rep.topByRam = pv.topByRam;
    rep.topByCpu = pv.topByCpu;
    rep.elevated = pv.elevated;
    rep.restrictedProcesses = pv.restrictedProcesses;
    rep.disks = source_.diskHealth().disks;
    rep.audit = source_.audit();
    rep.hasAudit = true;
    return jsonResponse(200, toJson(rep));
}
