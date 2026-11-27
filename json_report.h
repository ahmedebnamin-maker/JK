#pragma once
// JSON output for a back end / web API. Pure C++, no dependencies.
// Every function returns a complete JSON value (object or array).

#include <cstddef>
#include <string>
#include <vector>

#include "analyzer.h"
#include "audit_types.h"
#include "diagnosis.h"
#include "disk_health.h"
#include "disk_scan.h"
#include "hardware_types.h"
#include "process_types.h"

// Bump this when a field is renamed, removed or changes meaning (adding fields is safe).
// Every response of the back end starts with it, so a front end can detect a mismatch.
constexpr int kSchemaVersion = 1;

std::string jsonNumber(double v, int decimals = 1);   // finite numbers only, always "." as decimal point
std::string isoTimeUtc(long long unixTime);           // "2026-11-24T01:47:40Z"

// Everything the CLI (--json) and the HTTP API (/api/report) return, in one place.
struct Report {
    long long generatedAtUnix = 0;
    std::string dataSource;               // "windows" (this PC) or "demo" (invented): a UI should flag demo data
    HardwareInfo hw;
    Assessment assessment;
    LiveStats live;                       // average over the sampling window
    LiveDiagnosis diagnosis;
    std::vector<ProcessGroup> topByRam;
    std::vector<ProcessGroup> topByCpu;
    int sampleSeconds = 0;
    bool elevated = false;
    std::size_t restrictedProcesses = 0;
    std::vector<DiskHealth> disks;        // SMART health of each physical drive (empty = not read)
    SystemAudit audit;
    bool hasAudit = false;
};

std::string jsonEscape(const std::string& s);   // returns the escaped text WITHOUT surrounding quotes

std::string toJson(const HardwareInfo& hw);
std::string toJson(const Assessment& a);
std::string toJson(const LiveStats& s);
std::string toJson(const LiveDiagnosis& d);
std::string toJson(const std::vector<ProcessGroup>& groups);
std::string toJson(const ScanResult& r);
std::string toJson(const std::vector<DiskHealth>& disks);
std::string toJson(const SystemAudit& a);
std::string toJson(const TrimSummary& t);
std::string toJson(const SimulationResult& s);
std::string toJson(const HardwareCatalog& c);
std::string toJson(const Report& r);
