#include "data_source.h"

#include <algorithm>
#include <cmath>
#include <ctime>

LiveStats averageLive(const std::vector<LiveSample>& samples, std::size_t window, int* usedOut) {
    LiveStats avg;
    const std::size_t n = std::min(window, samples.size());
    if (usedOut) *usedOut = static_cast<int>(n);
    if (n == 0) return avg;
    for (std::size_t i = samples.size() - n; i < samples.size(); ++i) {
        const LiveStats& s = samples[i].stats;
        avg.cpuPercent += s.cpuPercent;
        avg.ramPercent += s.ramPercent;
        avg.ramUsedGB += s.ramUsedGB;
        avg.diskUsedPercent += s.diskUsedPercent;
        avg.downKBps += s.downKBps;
        avg.upKBps += s.upKBps;
    }
    const double d = static_cast<double>(n);
    avg.cpuPercent /= d;
    avg.ramPercent /= d;
    avg.ramUsedGB /= d;
    avg.diskUsedPercent /= d;
    avg.downKBps /= d;
    avg.upKBps /= d;
    return avg;
}

// ---------------------------------------------------------------------------
// DemoDataSource
// ---------------------------------------------------------------------------
DemoDataSource::DemoDataSource(long long fixedUnixTime) : fixedTime_(fixedUnixTime) {
    hw_.cpuName = "Intel(R) Core(TM) i5-10400 CPU @ 2.90GHz";
    hw_.logicalProcessors = 12;
    hw_.deviceModel = "SystemMonitor Demo Desktop";
    hw_.motherboard = "B460M PRO-VDH WIFI";
    hw_.totalRamGB = 11.7;
    hw_.ramModules = 2;
    hw_.ramSlotsTotal = 2;
    hw_.ramSpeedMHz = 2667;
    hw_.ramType = "DDR4";
    hw_.ramLikelySoldered = false;
    hw_.systemDrive = "C:";
    hw_.diskTotalGB = 402.4;
    hw_.diskFreeGB = 60.5;
    hw_.storageType = StorageType::SSD;
    hw_.volumes = {
        {"C:", "Windows", 402.4, 60.5, StorageType::SSD},
        {"D:", "Games & Data", 491.9, 210.3, StorageType::SSD},
    };
    hw_.screenWidth = 1920;
    hw_.screenHeight = 1080;
    hw_.refreshHz = 60;
    hw_.isLaptop = false;
    GpuInfo g;
    g.name = "Intel(R) UHD Graphics 630";
    g.vramGB = 0.125;
    hw_.gpus.push_back(g);
}

long long DemoDataSource::now() const {
    return fixedTime_ != 0 ? fixedTime_ : static_cast<long long>(std::time(nullptr));
}

LiveSample DemoDataSource::sampleAt(long long t) const {
    const double x = static_cast<double>(t % 100000);
    LiveSample s;
    s.unixTime = t;
    s.stats.cpuPercent = std::clamp(7.0 + 5.0 * std::sin(x * 0.7) + ((t % 23 == 0) ? 18.0 : 0.0), 0.0, 100.0);
    s.stats.ramPercent = 92.5 + 0.8 * std::sin(x * 0.21);
    s.stats.ramUsedGB = s.stats.ramPercent / 100.0 * hw_.totalRamGB;
    s.stats.diskUsedPercent = 85.0;
    s.stats.downKBps = std::max(0.0, 6.0 + 5.0 * std::sin(x * 0.5) + ((t % 31 == 0) ? 900.0 : 0.0));
    s.stats.upKBps = std::max(0.0, 3.0 + 2.5 * std::sin(x * 0.9) + ((t % 31 == 0) ? 120.0 : 0.0));
    return s;
}

HardwareInfo DemoDataSource::hardware() { return hw_; }

LiveView DemoDataSource::live() {
    LiveView v;
    v.available = true;
    const long long t = now();
    constexpr int kHistory = 120;
    v.history.reserve(kHistory);
    for (int i = kHistory - 1; i >= 0; --i) v.history.push_back(sampleAt(t - i));
    v.latest = v.history.back().stats;
    v.average = averageLive(v.history, 30, &v.averagedSamples);
    v.events = {
        {t - 45, "ram_pressure", v.latest.ramPercent, "chrome.exe", "RAM usage exceeded 90% threshold"},
    };
    return v;
}

ProcessView DemoDataSource::processes(std::size_t topN) {
    struct Row { const char* name; int count; double ramMB; double cpu; bool restricted; };
    static const Row rows[] = {
        {"chrome.exe", 24, 3120.4, 3.10, false},   {"svchost.exe", 68, 980.5, 0.90, true},
        {"Code.exe", 9, 1180.7, 1.20, false},      {"ms-teams.exe", 6, 620.0, 0.70, false},
        {"WhatsApp.exe", 5, 540.0, 0.30, false},   {"MsMpEng.exe", 1, 410.2, 1.80, true},
        {"explorer.exe", 1, 260.3, 0.40, false},   {"dwm.exe", 1, 190.1, 0.60, true},
        {"SearchHost.exe", 1, 150.0, 0.10, false}, {"System", 1, 0.1, 0.50, true},
    };
    std::vector<ProcessGroup> groups;
    for (const Row& r : rows) {
        ProcessGroup g;
        g.name = r.name;
        g.count = r.count;
        g.ramMB = r.ramMB;
        g.cpuPercent = r.cpu;
        g.anyRestricted = r.restricted;
        groups.push_back(g);
    }
    ProcessView v;
    v.available = true;
    v.averagedSamples = 10;
    v.elevated = false;
    v.restrictedProcesses = 14;
    v.topByRam = topByRam(groups, topN);
    v.topByCpu = topByCpu(groups, topN);
    return v;
}

ScanResult DemoDataSource::scan(const std::string& rootUtf8, std::size_t topN, double maxSeconds) {
    return scanTree(rootUtf8, topN, maxSeconds, 1);
}

ScanResult DemoDataSource::scanTree(const std::string& rootUtf8, std::size_t topN, double /*maxSeconds*/, int treeDepth) {
    // Canned answer: the demo never touches the real disk.
    struct Row { const char* sub; unsigned long long gb10; unsigned long long files; };
    static const Row rows[] = {
        {"AppData", 382, 118420}, {"Downloads", 214, 1893}, {"Videos", 160, 214}, {"Documents", 87, 5360}, {"Desktop", 31, 402},
    };
    ScanResult r;
    for (const Row& row : rows) {
        FolderSize f;
        f.path = rootUtf8 + "\\" + row.sub;
        f.bytes = row.gb10 * 107374182ULL;   // gb10 is "GB x 10"
        f.files = row.files;
        if (treeDepth > 1 && std::string(row.sub) == "AppData") {
            f.children.push_back({f.path + "\\Local", f.bytes * 70 / 100, f.files * 70 / 100, {}});
            f.children.push_back({f.path + "\\Roaming", f.bytes * 30 / 100, f.files * 30 / 100, {}});
        }
        r.totalBytes += f.bytes;
        r.folders.push_back(std::move(f));
    }
    if (topN > 0 && r.folders.size() > topN) r.folders.resize(topN);
    r.seconds = 0.4;
    return r;
}

SystemAudit DemoDataSource::audit() {
    SystemAudit a;
    a.uptimeSeconds = 3LL * 86400LL + 14400LL;
    a.secureBootEnabled = 1;
    a.tpmPresent = 1;
    a.tpmReady = 1;
    a.defenderEnabled = 1;
    a.firewallEnabled = 1;
    a.pendingReboot = 0;
    a.bitlockerSystemDrive = 0;
    a.elevated = false;
    a.startupApps = {
        {"Microsoft Edge AutoLaunch", "HKCU Run", "\"C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe\" --no-startup-window"},
        {"Discord", "HKCU Run", "\"C:\\Users\\<USER>\\AppData\\Local\\Discord\\Update.exe\" --processStart Discord.exe"},
    };
    const Assessment as = assess(hw_, 2026);
    assessSystemAudit(a, hw_, as);
    return a;
}

TrimSummary DemoDataSource::trimProcess(const std::string& processName, std::uint32_t pid) {
    TrimSummary t;
    if (processName.empty() && pid == 0) {
        t.message = "Specify processName or pid.";
        return t;
    }
    t.ok = true;
    t.trimmedCount = 1;
    t.target = !processName.empty() ? processName : ("PID " + std::to_string(pid));
    t.beforeMB = 640.0;
    t.afterMB = 210.0;
    t.freedMB = 430.0;
    t.message = "Demo trim completed for " + t.target + ".";
    return t;
}

// Three invented drives, one per state a front end must handle: good, warning, unreadable.
DiskHealthView DemoDataSource::diskHealth() {
    DiskHealthView v;
    v.available = true;

    DiskHealth a;
    a.index = 0; a.model = "Demo NVMe SSD 512GB"; a.bus = "NVMe"; a.sizeGB = 476.9;
    a.temperatureC = 38; a.powerOnHours = 4210; a.percentUsed = 3; a.spareLeftPercent = 100;
    a.spareThresholdPercent = 10; a.mediaErrors = 0;
    DiskHealth b;
    b.index = 1; b.model = "Demo HDD 1TB"; b.bus = "SATA"; b.sizeGB = 931.5;
    b.temperatureC = 41; b.powerOnHours = 21870; b.reallocatedSectors = 8; b.pendingSectors = 0; b.uncorrectableSectors = 0;
    a.smartAvailable = true;
    b.smartAvailable = true;
    DiskHealth c;
    c.index = 2; c.model = "Demo USB Drive"; c.bus = "USB"; c.sizeGB = 57.7;   // no SMART through a USB bridge
    for (DiskHealth* d : {&a, &b, &c}) {
        assessDiskHealth(*d);
        v.disks.push_back(*d);
    }
    return v;
}
