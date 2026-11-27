#include "windows_data_source.h"

#include <ctime>

WindowsDataSource::WindowsDataSource(std::chrono::milliseconds interval)
    : interval_(interval), hw_(SystemMonitor::readHardwareInfo()), elevated_(ProcessMonitor::isElevated()) {
    procMon_.listProcesses(false, 0);   // first call only takes the CPU baseline
    thread_ = std::thread([this] { run(); });
}

WindowsDataSource::~WindowsDataSource() {
    {
        std::lock_guard<std::mutex> lock(stopMutex_);
        stop_ = true;
    }
    stopCv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void WindowsDataSource::run() {
    while (true) {
        {
            std::unique_lock<std::mutex> lock(stopMutex_);
            if (stopCv_.wait_for(lock, interval_, [this] { return stop_; })) return;   // woken early = asked to stop
        }
        takeOneSample();
    }
}

void WindowsDataSource::takeOneSample() {
    // The slow part (talking to Windows) happens OUTSIDE the lock, so readers are never kept waiting.
    LiveSample sample;
    sample.unixTime = static_cast<long long>(std::time(nullptr));
    sample.stats = monitor_.readStats();
    const std::vector<ProcessSnapshot> procs = procMon_.listProcesses(false, 0);
    std::vector<ProcessGroup> groups = groupProcesses(procs);
    std::size_t restricted = 0;
    for (const ProcessSnapshot& p : procs) {
        if (p.accessRestricted) ++restricted;
    }

    const std::vector<ProcessGroup> topRam = topByRam(groups, 1);
    const std::vector<ProcessGroup> topCpu = topByCpu(groups, 1);
    const std::string ramCulprit = topRam.empty() ? "" : topRam.front().name;
    const std::string cpuCulprit = topCpu.empty() ? "" : topCpu.front().name;

    std::unique_lock<std::mutex> lock(dataMutex_);
    history_.push_back(sample);
    while (history_.size() > kHistorySamples) history_.pop_front();
    processWindow_.push_back(std::move(groups));
    while (processWindow_.size() > kProcessWindow) processWindow_.pop_front();
    restricted_ = restricted;

    auto pushEvent = [&](const char* kind, double val, const std::string& culprit, std::string detail) {
        AnomalyEvent ev;
        ev.unixTime = sample.unixTime;
        ev.kind = kind;
        ev.value = val;
        ev.culprit = culprit;
        ev.detail = std::move(detail);
        events_.push_back(std::move(ev));
        while (events_.size() > kMaxEvents) events_.pop_front();
    };
    if (sample.stats.cpuPercent >= 85.0 && (sample.unixTime - lastCpuEventUnix_) >= 15) {
        lastCpuEventUnix_ = sample.unixTime;
        pushEvent("cpu_spike", sample.stats.cpuPercent, cpuCulprit, "CPU usage exceeded 85%");
    }
    if (sample.stats.ramPercent >= 88.0 && (sample.unixTime - lastRamEventUnix_) >= 15) {
        lastRamEventUnix_ = sample.unixTime;
        pushEvent("ram_pressure", sample.stats.ramPercent, ramCulprit, "RAM usage exceeded 88%");
    }
    const double totalNetKBps = sample.stats.downKBps + sample.stats.upKBps;
    if (totalNetKBps >= 25600.0 && (sample.unixTime - lastNetEventUnix_) >= 15) {
        lastNetEventUnix_ = sample.unixTime;
        pushEvent("net_burst", totalNetKBps / 1024.0, "", "Network transfer exceeded 25 MB/s");
    }
    lock.unlock();

    const auto now = std::chrono::steady_clock::now();
    if (now >= nextDiskRead_) {
        nextDiskRead_ = now + kDiskHealthRefresh;
        try {
            std::vector<DiskHealth> disks = readDiskHealthWindows();   // slow: outside the lock
            std::lock_guard<std::mutex> lock2(dataMutex_);
            disks_ = std::move(disks);
            disksReady_ = true;
        } catch (...) {
            // keep the previous reading; try again at the next refresh
        }
    }
    if (now >= nextAuditRead_) {
        nextAuditRead_ = now + kAuditRefresh;
        try {
            const Assessment spec = assess(hw_, 2026);
            SystemAudit a = ProcessMonitor::readSystemAudit(hw_, spec, elevated_);
            std::lock_guard<std::mutex> lock2(dataMutex_);
            audit_ = std::move(a);
            auditReady_ = true;
        } catch (...) {
            // keep previous audit
        }
    }
}

DiskHealthView WindowsDataSource::diskHealth() {
    DiskHealthView v;
    std::lock_guard<std::mutex> lock(dataMutex_);
    v.available = disksReady_;
    v.disks = disks_;
    return v;
}

HardwareInfo WindowsDataSource::hardware() { return hw_; }

LiveView WindowsDataSource::live() {
    LiveView v;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        v.history.assign(history_.begin(), history_.end());
        v.events.assign(events_.begin(), events_.end());
    }
    if (v.history.empty()) return v;   // the first reading has not happened yet
    v.available = true;
    v.latest = v.history.back().stats;
    v.average = averageLive(v.history, kAverageWindow, &v.averagedSamples);
    return v;
}

ProcessView WindowsDataSource::processes(std::size_t topN) {
    std::vector<std::vector<ProcessGroup>> window;
    ProcessView v;
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        window.assign(processWindow_.begin(), processWindow_.end());
        v.restrictedProcesses = restricted_;
    }
    v.elevated = elevated_;
    if (window.empty()) return v;
    ProcessAverager averager;
    for (const auto& sample : window) averager.add(sample);
    const std::vector<ProcessGroup> groups = averager.averaged();
    v.available = true;
    v.averagedSamples = averager.samples();
    v.topByRam = topByRam(groups, topN);
    v.topByCpu = topByCpu(groups, topN);
    return v;
}

ScanResult WindowsDataSource::scan(const std::string& rootUtf8, std::size_t topN, double maxSeconds) {
    return scanLargestFolders(rootUtf8, topN, maxSeconds);
}

ScanResult WindowsDataSource::scanTree(const std::string& rootUtf8, std::size_t topN, double maxSeconds, int treeDepth) {
    return scanLargestFolders(rootUtf8, topN, maxSeconds, 16, treeDepth);
}

SystemAudit WindowsDataSource::audit() {
    {
        std::lock_guard<std::mutex> lock(dataMutex_);
        if (auditReady_) return audit_;
    }
    const Assessment spec = assess(hw_, 2026);
    SystemAudit a = ProcessMonitor::readSystemAudit(hw_, spec, elevated_);
    std::lock_guard<std::mutex> lock(dataMutex_);
    audit_ = a;
    auditReady_ = true;
    return a;
}

TrimSummary WindowsDataSource::trimProcess(const std::string& processName, std::uint32_t pid) {
    return ProcessMonitor::trimByNameOrPid(processName, pid);
}
