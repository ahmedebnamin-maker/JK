#pragma once
// WHERE THE DATA COMES FROM.
//
// The HTTP API (api_service.*) talks only to the interface IDataSource. It does not know, and does
// not care, whether the numbers come from Windows, from a fake generator or from a test.
//   IDataSource            <- the contract ("what can you give me?")
//     DemoDataSource       <- invented but realistic data: runs on any OS (front-end work, tests)
//     WindowsDataSource    <- the real thing (windows_data_source.*, Windows only)
// This is polymorphism + dependency injection: swap the object, the API code stays the same.

#include <cstddef>
#include <string>
#include <vector>

#include "audit_types.h"
#include "disk_health.h"
#include "disk_scan.h"
#include "hardware_types.h"
#include "process_types.h"

struct LiveSample {
    long long unixTime = 0;   // seconds since 1970
    LiveStats stats;
};

struct AnomalyEvent {
    long long unixTime = 0;
    std::string kind;         // "cpu_spike", "ram_pressure", "net_burst"
    double value = 0.0;
    std::string culprit;      // top process at that moment (optional)
    std::string detail;
};

struct LiveView {
    bool available = false;           // false until the first sample exists
    LiveStats latest;
    LiveStats average;                // over the last `averagedSamples` samples (a rolling window)
    int averagedSamples = 0;
    std::vector<LiveSample> history;  // oldest first, up to last ~5 minutes
    std::vector<AnomalyEvent> events; // recent threshold crossings (spikes/pressure)
};

struct ProcessView {
    bool available = false;
    std::vector<ProcessGroup> topByRam;
    std::vector<ProcessGroup> topByCpu;
    int averagedSamples = 0;
    bool elevated = false;
    std::size_t restrictedProcesses = 0;   // processes that could not be inspected without Administrator rights
};

// Average of the last `window` samples (all of them if there are fewer). `usedOut` receives how many were used.
LiveStats averageLive(const std::vector<LiveSample>& samples, std::size_t window, int* usedOut = nullptr);

class IDataSource {
public:
    virtual ~IDataSource() = default;

    virtual HardwareInfo hardware() = 0;                       // static info, read once and cached
    virtual LiveView live() = 0;                               // latest reading + rolling average + history
    virtual ProcessView processes(std::size_t topN) = 0;       // top apps by RAM and by CPU (grouped by name)
    virtual ScanResult scan(const std::string& rootUtf8, std::size_t topN, double maxSeconds) = 0;
    virtual ScanResult scanTree(const std::string& rootUtf8, std::size_t topN, double maxSeconds, int treeDepth) {
        (void)treeDepth;
        return scan(rootUtf8, topN, maxSeconds);
    }
    virtual std::string name() const = 0;                      // "windows", "demo" ...
    // SMART health of the physical drives. A source that cannot read it simply reports "not available".
    virtual DiskHealthView diskHealth() { return DiskHealthView(); }
    // Security & readiness audit (Secure Boot, TPM, Defender, Firewall, Uptime, Startup apps).
    virtual SystemAudit audit() { return SystemAudit(); }
    // Safe working-set trim by process name or PID.
    virtual TrimSummary trimProcess(const std::string& processName, std::uint32_t pid = 0) {
        (void)processName; (void)pid;
        TrimSummary t;
        t.message = "Memory trim is not supported by this data source.";
        return t;
    }
};

// Invented data that looks like a real, slightly overloaded desktop (RAM at ~92%).
// Values depend only on the clock, so they move every second but never need an OS.
class DemoDataSource : public IDataSource {
public:
    explicit DemoDataSource(long long fixedUnixTime = 0);      // 0 = follow the real clock; otherwise frozen at that time

    HardwareInfo hardware() override;
    LiveView live() override;
    ProcessView processes(std::size_t topN) override;
    ScanResult scan(const std::string& rootUtf8, std::size_t topN, double maxSeconds) override;
    ScanResult scanTree(const std::string& rootUtf8, std::size_t topN, double maxSeconds, int treeDepth) override;
    DiskHealthView diskHealth() override;
    SystemAudit audit() override;
    TrimSummary trimProcess(const std::string& processName, std::uint32_t pid = 0) override;
    std::string name() const override { return "demo"; }

private:
    long long now() const;
    LiveSample sampleAt(long long t) const;

    long long fixedTime_;
    HardwareInfo hw_;
};
