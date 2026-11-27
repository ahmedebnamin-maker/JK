#include "sys_extensions.h"

#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <psapi.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <iomanip>
#include <iterator>
#include <sstream>

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

namespace {

constexpr double kMB = 1024.0 * 1024.0;

std::string fmt1(double v) {
    if (!std::isfinite(v) || v < 0.0) v = 0.0;
    std::ostringstream o;
    o << std::fixed << std::setprecision(1) << v;
    return o.str();
}

std::string formatMB(double mb) { return fmt1(mb) + " MB"; }

uint64_t fileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
}

uint64_t safeSub(uint64_t now, uint64_t before) { return now >= before ? (now - before) : 0ULL; }

std::string wideToUtf8(const wchar_t* w) {
    if (!w || w[0] == L'\0') return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    int written = WideCharToMultiByte(CP_UTF8, 0, w, -1, &out[0], needed, nullptr, nullptr);
    if (written <= 0) return {};
    return out;
}

// Least-privilege memory query: PROCESS_QUERY_LIMITED_INFORMATION is enough on
// current Windows. If the OS still refuses, retry once with VM_READ added.
bool queryWorkingSetBytes(DWORD pid, HANDLE limitedHandle, std::size_t& bytesOut, DWORD& errOut) {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (limitedHandle &&
        GetProcessMemoryInfo(limitedHandle, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        bytesOut = pmc.WorkingSetSize;
        return true;
    }
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ, FALSE, pid);
    if (!h) {
        errOut = GetLastError();
        return false;
    }
    pmc = {};
    pmc.cb = sizeof(pmc);
    const BOOL ok = GetProcessMemoryInfo(h, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
    if (ok) bytesOut = pmc.WorkingSetSize; else errOut = GetLastError();
    CloseHandle(h);
    return ok != FALSE;
}

// Quotes one argument for a Windows command line (CommandLineToArgvW rules).
std::wstring quoteArg(const std::wstring& arg) {
    if (!arg.empty() && arg.find_first_of(L" \t\n\v\"") == std::wstring::npos) return arg;
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t c : arg) {
        if (c == L'\\') {
            ++backslashes;
        } else if (c == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            out.push_back(c);
            backslashes = 0;
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

}  // namespace

// ============================================================================
// ProcessMonitor
// ============================================================================
ProcessMonitor::ProcessMonitor() : lastSampleTime_(std::chrono::steady_clock::now()) {}

bool ProcessMonitor::readSystemTotal100ns(uint64_t& totalOut) {
    FILETIME idle{}, kernel{}, user{};
    if (!GetSystemTimes(&idle, &kernel, &user)) return false;
    totalOut = fileTimeToU64(kernel) + fileTimeToU64(user);   // across ALL logical CPUs
    return true;
}

std::vector<ProcessSnapshot> ProcessMonitor::listProcesses(bool sortByCpu, std::size_t limit) {
    std::vector<ProcessSnapshot> result;

    uint64_t sysTotalNow = 0;
    const bool sysOk = readSystemTotal100ns(sysTotalNow);

    const auto nowTp = std::chrono::steady_clock::now();
    const double elapsedSec =
        hasBaseline_ ? std::chrono::duration<double>(nowTp - lastSampleTime_).count() : 0.0;

    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return result;

    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);

    std::unordered_map<uint32_t, CpuSample> nextSamples;
    nextSamples.reserve(256);

    if (Process32FirstW(snap, &pe)) {
        do {
            const uint32_t pid = static_cast<uint32_t>(pe.th32ProcessID);
            if (pid == 0) continue;

            ProcessSnapshot item;
            item.pid = pid;
            item.name = sanitizeProcessName(wideToUtf8(pe.szExeFile));
            if (item.name.empty()) item.name = "<unknown>";

            HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
            if (hProc) {
                std::size_t wsBytes = 0;
                DWORD memErr = 0;
                if (queryWorkingSetBytes(static_cast<DWORD>(pid), hProc, wsBytes, memErr)) {
                    item.ramMB = static_cast<double>(wsBytes) / kMB;
                } else if (memErr == ERROR_ACCESS_DENIED) {
                    item.accessRestricted = true;
                }

                FILETIME createFt{}, exitFt{}, kernelFt{}, userFt{};
                if (sysOk && GetProcessTimes(hProc, &createFt, &exitFt, &kernelFt, &userFt)) {
                    CpuSample cur;
                    cur.procKernel100ns = fileTimeToU64(kernelFt);
                    cur.procUser100ns = fileTimeToU64(userFt);
                    cur.create100ns = fileTimeToU64(createFt);
                    cur.sysTotal100ns = sysTotalNow;

                    auto prevIt = prevSamples_.find(pid);
                    if (hasBaseline_ && prevIt != prevSamples_.end() && elapsedSec > 0.01 &&
                        prevIt->second.create100ns == cur.create100ns) {   // same PID but a NEW process: no comparison
                        const uint64_t dProc = safeSub(cur.procKernel100ns, prevIt->second.procKernel100ns) +
                                               safeSub(cur.procUser100ns, prevIt->second.procUser100ns);
                        const uint64_t dSys = safeSub(cur.sysTotal100ns, prevIt->second.sysTotal100ns);
                        if (dSys > 0) {
                            // dSys already sums all logical CPUs, so this is "% of the whole machine".
                            const double rawPct = static_cast<double>(dProc) / static_cast<double>(dSys) * 100.0;
                            item.cpuPercent = std::clamp(rawPct, 0.0, 100.0);
                        }
                    }
                    nextSamples[pid] = cur;
                }
                CloseHandle(hProc);
            } else {
                if (GetLastError() == ERROR_ACCESS_DENIED) item.accessRestricted = true;
            }

            result.push_back(std::move(item));
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    if (sysOk) {
        prevSamples_ = std::move(nextSamples);
        lastSampleTime_ = nowTp;
        hasBaseline_ = true;
    }

    if (sortByCpu) {
        std::sort(result.begin(), result.end(), [](const ProcessSnapshot& a, const ProcessSnapshot& b) {
            if (a.cpuPercent != b.cpuPercent) return a.cpuPercent > b.cpuPercent;
            return a.ramMB > b.ramMB;
        });
    } else {
        std::sort(result.begin(), result.end(), [](const ProcessSnapshot& a, const ProcessSnapshot& b) {
            if (a.ramMB != b.ramMB) return a.ramMB > b.ramMB;
            return a.cpuPercent > b.cpuPercent;
        });
    }
    if (limit > 0 && result.size() > limit) result.resize(limit);
    return result;
}

TrimResult ProcessMonitor::trimWorkingSet(uint32_t pid) {
    TrimResult res;

    if (pid == 0 || pid == 4) {
        res.errorCode = ERROR_ACCESS_DENIED;
        res.message = "Refusing to trim protected system process (PID " + std::to_string(pid) + ").";
        return res;
    }

    HANDLE hProc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (!hProc) {
        const DWORD err = GetLastError();
        res.errorCode = static_cast<uint32_t>(err);
        if (err == ERROR_ACCESS_DENIED) {
            res.needsElevation = true;
            res.message = "Access denied while opening the process for a memory trim (Administrator rights may be required).";
        } else if (err == ERROR_INVALID_PARAMETER) {
            res.message = "Process does not exist or has already exited.";
        } else {
            res.message = "Failed to open target process (Win32 error " + std::to_string(err) + ").";
        }
        return res;
    }

    std::size_t beforeBytes = 0;
    DWORD ignored = 0;
    if (queryWorkingSetBytes(static_cast<DWORD>(pid), hProc, beforeBytes, ignored)) {
        res.beforeMB = static_cast<double>(beforeBytes) / kMB;
    }

    const BOOL trimmed = EmptyWorkingSet(hProc);
    const DWORD trimErr = trimmed ? ERROR_SUCCESS : GetLastError();

    std::size_t afterBytes = 0;
    const bool haveAfter = trimmed && queryWorkingSetBytes(static_cast<DWORD>(pid), hProc, afterBytes, ignored);
    CloseHandle(hProc);

    if (!trimmed) {
        res.errorCode = static_cast<uint32_t>(trimErr);
        if (trimErr == ERROR_ACCESS_DENIED) {
            res.needsElevation = true;
            res.message = "EmptyWorkingSet denied (Administrator rights may be required).";
        } else {
            res.message = "EmptyWorkingSet failed (Win32 error " + std::to_string(trimErr) + ").";
        }
        return res;
    }

    if (haveAfter) {
        res.afterMB = static_cast<double>(afterBytes) / kMB;
        res.freedMB = std::max(0.0, res.beforeMB - res.afterMB);
    }
    res.ok = true;
    res.errorCode = 0;
    res.message = "Trimmed working set: before " + formatMB(res.beforeMB) + " -> after " + formatMB(res.afterMB) +
                  " (freed ~" + formatMB(res.freedMB) + "). Windows may load the pages back as the app runs.";
    return res;
}

bool ProcessMonitor::isElevated() {
    HANDLE token = nullptr;
    TOKEN_ELEVATION elev{};
    DWORD retLen = 0;
    bool elevated = false;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        if (GetTokenInformation(token, TokenElevation, &elev, sizeof(elev), &retLen)) {
            elevated = (elev.TokenIsElevated != 0);
        }
        CloseHandle(token);
    }
    return elevated;
}

bool ProcessMonitor::relaunchAsAdmin(const char* extraArg, bool closeCurrentProcessOnSuccess, uint32_t* errorOut) {
    if (errorOut) *errorOut = 0;
    if (isElevated()) return true;

    wchar_t exePath[MAX_PATH * 2]{};
    const DWORD len = GetModuleFileNameW(nullptr, exePath, static_cast<DWORD>(std::size(exePath)));
    if (len == 0 || len >= std::size(exePath)) {
        if (errorOut) *errorOut = GetLastError();
        return false;
    }

    // Rebuild the original arguments (skip argv[0]) so --json, --usecase ... survive the restart.
    std::wstring params;
    int argc = 0;
    if (LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc)) {
        for (int i = 1; i < argc; ++i) {
            if (!params.empty()) params += L' ';
            params += quoteArg(argv[i]);
        }
        LocalFree(argv);
    }
    if (extraArg && extraArg[0]) {
        if (!params.empty()) params += L' ';
        params += quoteArg(std::wstring(extraArg, extraArg + std::char_traits<char>::length(extraArg)));
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";          // shows the UAC prompt
    sei.lpFile = exePath;
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.nShow = SW_SHOWNORMAL;

    if (!ShellExecuteExW(&sei)) {
        if (errorOut) *errorOut = GetLastError();   // ERROR_CANCELLED (1223) = user pressed "No"
        return false;
    }
    if (sei.hProcess) CloseHandle(sei.hProcess);

    if (closeCurrentProcessOnSuccess) std::exit(0);
    return true;
}

namespace {

std::string lowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

bool isProtectedProcessName(const std::string& name) {
    const std::string low = lowerAscii(name);
    static const char* const kProtected[] = {
        "system", "registry", "smss.exe", "csrss.exe", "wininit.exe", "services.exe",
        "lsass.exe", "winlogon.exe", "dwm.exe", "memory compression", "svchost.exe"
    };
    for (const char* p : kProtected) {
        if (low == p) return true;
    }
    return false;
}

bool readRegDword(HKEY root, const wchar_t* subkey, const wchar_t* valueName, DWORD& out) {
    DWORD type = 0;
    DWORD sz = sizeof(out);
    const LONG rc = RegGetValueW(root, subkey, valueName, RRF_RT_REG_DWORD, &type, &out, &sz);
    return rc == ERROR_SUCCESS;
}

bool regKeyExists(HKEY root, const wchar_t* subkey) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hk) == ERROR_SUCCESS) {
        RegCloseKey(hk);
        return true;
    }
    return false;
}

bool regValueExists(HKEY root, const wchar_t* subkey, const wchar_t* valueName) {
    DWORD type = 0, sz = 0;
    const LONG rc = RegGetValueW(root, subkey, valueName, RRF_RT_ANY, &type, nullptr, &sz);
    return rc == ERROR_SUCCESS || rc == ERROR_MORE_DATA;
}

int queryServiceRunning(const wchar_t* serviceName) {
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (!scm) return -1;
    SC_HANDLE svc = OpenServiceW(scm, serviceName, SERVICE_QUERY_STATUS);
    if (!svc) {
        CloseServiceHandle(scm);
        return 0;
    }
    SERVICE_STATUS_PROCESS ssp{};
    DWORD needed = 0;
    int running = -1;
    if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, reinterpret_cast<LPBYTE>(&ssp), sizeof(ssp), &needed)) {
        running = (ssp.dwCurrentState == SERVICE_RUNNING) ? 1 : 0;
    }
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    return running;
}

void readRunKey(HKEY root, const wchar_t* subkey, const char* sourceLabel, std::vector<StartupItem>& out) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(root, subkey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return;
    wchar_t nameBuf[256];
    wchar_t valBuf[1024];
    for (DWORD i = 0; i < 200; ++i) {
        DWORD nameLen = static_cast<DWORD>(std::size(nameBuf));
        DWORD valBytes = sizeof(valBuf);
        DWORD type = 0;
        const LONG rc = RegEnumValueW(hk, i, nameBuf, &nameLen, nullptr, &type,
                                      reinterpret_cast<LPBYTE>(valBuf), &valBytes);
        if (rc == ERROR_NO_MORE_ITEMS) break;
        if (rc != ERROR_SUCCESS) continue;
        if (type != REG_SZ && type != REG_EXPAND_SZ) continue;
        const std::size_t wlen = valBytes / sizeof(wchar_t);
        if (wlen < std::size(valBuf)) valBuf[wlen] = L'\0';
        else valBuf[std::size(valBuf) - 1] = L'\0';

        StartupItem item;
        item.name = wideToUtf8(nameBuf);
        item.source = sourceLabel;
        item.commandRedacted = redactSensitivePaths(wideToUtf8(valBuf));
        if (!item.name.empty()) out.push_back(std::move(item));
    }
    RegCloseKey(hk);
}

#pragma pack(push, 1)
struct TbsDeviceInfoCompat {
    UINT32 structVersion;
    UINT32 tpmVersion;
    UINT32 tpmInterfaceType;
    UINT32 tpmImpRevision;
};
#pragma pack(pop)

void checkTpmStatus(int& present, int& ready) {
    HMODULE tbs = LoadLibraryExW(L"tbs.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (tbs) {
        using FnGetInfo = UINT32(WINAPI*)(UINT32, void*);
        auto fn = reinterpret_cast<FnGetInfo>(GetProcAddress(tbs, "Tbsi_GetDeviceInfo"));
        if (fn) {
            TbsDeviceInfoCompat info{};
            const UINT32 res = fn(sizeof(info), &info);
            if (res == 0) {
                present = 1;
                ready = (info.tpmVersion >= 2) ? 1 : 0;
                FreeLibrary(tbs);
                return;
            }
            if (res == 0x8028400Fu /* TBS_E_TPM_NOT_FOUND */) {
                present = 0;
                ready = 0;
                FreeLibrary(tbs);
                return;
            }
        }
        FreeLibrary(tbs);
    }
    if (regKeyExists(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\TPM")) {
        DWORD start = 4;
        if (readRegDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\TPM", L"Start", start) && start <= 3) {
            present = 1;
        }
    }
}

}  // namespace

TrimSummary ProcessMonitor::trimByNameOrPid(const std::string& processName, uint32_t pid) {
    TrimSummary sum;
    sum.target = !processName.empty() ? processName : ("PID " + std::to_string(pid));

    if (pid != 0) {
        if (pid == 0 || pid == 4) {
            sum.message = "Refusing to trim protected system process.";
            return sum;
        }
        const TrimResult tr = trimWorkingSet(pid);
        sum.ok = tr.ok;
        sum.needsElevation = tr.needsElevation;
        sum.trimmedCount = tr.ok ? 1 : 0;
        sum.failedCount = tr.ok ? 0 : 1;
        sum.beforeMB = tr.beforeMB;
        sum.afterMB = tr.afterMB;
        sum.freedMB = tr.freedMB;
        sum.message = tr.message;
        return sum;
    }

    if (processName.empty()) {
        sum.message = "Specify processName or pid.";
        return sum;
    }
    if (isProtectedProcessName(processName)) {
        sum.message = "Refusing to trim protected Windows process: " + processName;
        return sum;
    }

    const std::string targetLow = lowerAscii(processName);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        sum.message = "Could not enumerate running processes.";
        return sum;
    }

    std::vector<uint32_t> pids;
    PROCESSENTRY32W pe{};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            const uint32_t p = static_cast<uint32_t>(pe.th32ProcessID);
            if (p == 0 || p == 4) continue;
            if (lowerAscii(sanitizeProcessName(wideToUtf8(pe.szExeFile))) == targetLow) {
                pids.push_back(p);
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);

    if (pids.empty()) {
        sum.message = "No running process matched '" + processName + "'.";
        return sum;
    }

    for (uint32_t p : pids) {
        const TrimResult tr = trimWorkingSet(p);
        if (tr.ok) {
            ++sum.trimmedCount;
            sum.beforeMB += tr.beforeMB;
            sum.afterMB += tr.afterMB;
            sum.freedMB += tr.freedMB;
        } else {
            ++sum.failedCount;
            sum.needsElevation = sum.needsElevation || tr.needsElevation;
        }
    }

    sum.ok = (sum.trimmedCount > 0);
    if (sum.ok) {
        sum.message = "Trimmed " + std::to_string(sum.trimmedCount) + " instance(s) of " + processName +
                      ": freed ~" + formatMB(sum.freedMB) + " (" + formatMB(sum.beforeMB) + " -> " +
                      formatMB(sum.afterMB) + ").";
    } else {
        sum.message = sum.needsElevation
                          ? "Access denied trimming " + processName + " (try running with --elevate)."
                          : "Could not trim " + processName + ".";
    }
    return sum;
}

SystemAudit ProcessMonitor::readSystemAudit(const HardwareInfo& hw, const Assessment& assessment, bool elevated) {
    SystemAudit a;
    a.elevated = elevated;
    a.uptimeSeconds = static_cast<long long>(GetTickCount64() / 1000ULL);

    DWORD v = 0;
    if (readRegDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State",
                     L"UEFISecureBootEnabled", v)) {
        a.secureBootEnabled = (v != 0) ? 1 : 0;
    }

    checkTpmStatus(a.tpmPresent, a.tpmReady);

    const int wdSvc = queryServiceRunning(L"WinDefend");
    if (wdSvc == 0) {
        a.defenderEnabled = 0;
    } else if (wdSvc == 1) {
        DWORD disabled = 0;
        if (readRegDword(HKEY_LOCAL_MACHINE,
                         L"SOFTWARE\\Microsoft\\Windows Defender\\Real-Time Protection",
                         L"DisableRealtimeMonitoring", disabled)) {
            a.defenderEnabled = (disabled == 0) ? 1 : 0;
        } else {
            a.defenderEnabled = 1;
        }
    }

    DWORD fwStd = 1, fwPub = 1;
    const bool hasStd = readRegDword(HKEY_LOCAL_MACHINE,
                                     L"SYSTEM\\CurrentControlSet\\Services\\SharedAccess\\Parameters\\FirewallPolicy\\StandardProfile",
                                     L"EnableFirewall", fwStd);
    const bool hasPub = readRegDword(HKEY_LOCAL_MACHINE,
                                     L"SYSTEM\\CurrentControlSet\\Services\\SharedAccess\\Parameters\\FirewallPolicy\\PublicProfile",
                                     L"EnableFirewall", fwPub);
    if (hasStd || hasPub) {
        a.firewallEnabled = (fwStd != 0 && fwPub != 0) ? 1 : 0;
    }

    const bool pending =
        regKeyExists(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Component Based Servicing\\RebootPending") ||
        regKeyExists(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\WindowsUpdate\\Auto Update\\RebootRequired") ||
        regValueExists(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager", L"PendingFileRenameOperations");
    a.pendingReboot = pending ? 1 : 0;

    readRunKey(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", "HKCU Run", a.startupApps);
    readRunKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Run", "HKLM Run", a.startupApps);
    readRunKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run", "HKLM Run (32-bit)", a.startupApps);

    // Also include per-user Startup folder shortcuts.
    wchar_t appData[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH) > 0) {
        const std::filesystem::path startupDir =
            std::filesystem::path(appData) / L"Microsoft" / L"Windows" / L"Start Menu" / L"Programs" / L"Startup";
        std::error_code ec;
        if (std::filesystem::is_directory(startupDir, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(startupDir, ec)) {
                if (ec) break;
                const std::string fname = wideToUtf8(entry.path().filename().c_str());
                if (fname.empty() || fname == "desktop.ini") continue;
                StartupItem item;
                item.name = fname;
                item.source = "Startup Folder";
                item.commandRedacted = redactSensitivePaths(wideToUtf8(entry.path().c_str()));
                a.startupApps.push_back(std::move(item));
            }
        }
    }

    assessSystemAudit(a, hw, assessment);
    return a;
}
