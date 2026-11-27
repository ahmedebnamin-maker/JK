// DEV/TEST ONLY: stands in for monitor.cpp and sys_extensions.cpp (which need Windows) so the rest of the
// program can be built, run and thread-checked on Linux. It reports the same invented desktop as DemoDataSource.
// Never part of the Windows build.
#include <atomic>
#include <chrono>
#include <ctime>

#include "data_source.h"
#include "monitor.h"
#include "sys_extensions.h"

namespace {
DemoDataSource& demo() {
    static DemoDataSource d;   // follows the real clock
    return d;
}
}  // namespace

SystemMonitor::SystemMonitor() {}
HardwareInfo SystemMonitor::readHardwareInfo() { return demo().hardware(); }
LiveStats SystemMonitor::readStats() { return demo().live().latest; }
void SystemMonitor::hardenProcess() {}
void SystemMonitor::enableUtf8Console() {}

ProcessMonitor::ProcessMonitor() {}
std::vector<ProcessSnapshot> ProcessMonitor::listProcesses(bool, std::size_t) {
    const ProcessView v = demo().processes(50);
    std::vector<ProcessSnapshot> out;
    std::uint32_t pid = 100;
    for (const ProcessGroup& g : v.topByRam) {
        for (int i = 0; i < g.count; ++i) {   // spread each group over `count` processes, like the real thing
            ProcessSnapshot p;
            p.pid = pid++;
            p.name = g.name;
            p.ramMB = g.ramMB / g.count;
            p.cpuPercent = g.cpuPercent / g.count;
            p.accessRestricted = g.anyRestricted;
            out.push_back(p);
        }
    }
    return out;
}
bool ProcessMonitor::isElevated() { return false; }
std::vector<DiskHealth> readDiskHealthWindows() { return demo().diskHealth().disks; }
bool ProcessMonitor::relaunchAsAdmin(const char*, bool, std::uint32_t* errorOut) {
    if (errorOut) *errorOut = 1223;
    return false;
}
TrimSummary ProcessMonitor::trimByNameOrPid(const std::string& processName, uint32_t pid) {
    return demo().trimProcess(processName, pid);
}
SystemAudit ProcessMonitor::readSystemAudit(const HardwareInfo&, const Assessment&, bool) {
    return demo().audit();
}
