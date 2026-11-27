#pragma once
// The REAL data source: a background thread reads the PC once a second (CPU, RAM, disk, network and the
// process list) and keeps the last two minutes. The web page asks "what is the latest?" and gets an instant
// answer; it never makes the PC do work per request.
//
// It only talks to SystemMonitor and ProcessMonitor (which hold the Windows API calls), so this class itself
// is portable and its threading is tested on Linux with a fake Windows layer.

#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <vector>

#include "data_source.h"
#include "disk_health_reader.h"
#include "monitor.h"
#include "sys_extensions.h"

class WindowsDataSource : public IDataSource {
public:
    // `interval` is how often to read; tests use a few milliseconds.
    explicit WindowsDataSource(std::chrono::milliseconds interval = std::chrono::milliseconds(1000));
    ~WindowsDataSource() override;   // stops the thread and waits for it

    WindowsDataSource(const WindowsDataSource&) = delete;
    WindowsDataSource& operator=(const WindowsDataSource&) = delete;

    HardwareInfo hardware() override;
    LiveView live() override;
    ProcessView processes(std::size_t topN) override;
    ScanResult scan(const std::string& rootUtf8, std::size_t topN, double maxSeconds) override;
    ScanResult scanTree(const std::string& rootUtf8, std::size_t topN, double maxSeconds, int treeDepth) override;
    DiskHealthView diskHealth() override;
    SystemAudit audit() override;
    TrimSummary trimProcess(const std::string& processName, std::uint32_t pid = 0) override;
    std::string name() const override { return "windows"; }

private:
    void run();                      // the sampler thread
    void takeOneSample();

    static constexpr std::size_t kHistorySamples = 300;     // ~5 minutes of charts
    static constexpr std::size_t kMaxEvents = 50;           // recent spike / pressure timeline events
    static constexpr std::size_t kAverageWindow = 30;       // "live" average used by the advice
    // SMART changes slowly, and reading it can wake a sleeping hard disk: so only every 15 minutes.
    static constexpr std::chrono::minutes kDiskHealthRefresh{15};
    static constexpr std::chrono::seconds kAuditRefresh{60};
    static constexpr std::size_t kProcessWindow = 10;       // process lists are averaged over ~10 readings

    const std::chrono::milliseconds interval_;
    const HardwareInfo hw_;          // read once
    const bool elevated_;

    SystemMonitor monitor_;          // used by the sampler thread only
    ProcessMonitor procMon_;         // used by the sampler thread only
    std::chrono::steady_clock::time_point nextDiskRead_{};   // sampler thread only; the epoch = "read right away"
    std::chrono::steady_clock::time_point nextAuditRead_{};
    long long lastCpuEventUnix_ = 0;
    long long lastRamEventUnix_ = 0;
    long long lastNetEventUnix_ = 0;

    std::mutex dataMutex_;           // guards the live/process/disk/audit members below
    std::deque<LiveSample> history_;
    std::deque<AnomalyEvent> events_;
    std::deque<std::vector<ProcessGroup>> processWindow_;
    std::size_t restricted_ = 0;
    std::vector<DiskHealth> disks_;
    bool disksReady_ = false;
    SystemAudit audit_;
    bool auditReady_ = false;

    std::mutex stopMutex_;
    std::condition_variable stopCv_;
    bool stop_ = false;

    std::thread thread_;             // declared LAST: it starts only after everything above exists
};
