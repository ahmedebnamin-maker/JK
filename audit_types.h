#pragma once
// System security & readiness audit types + pure C++ scoring/findings.
// Windows collectors populate raw flags and startup items; assessSystemAudit()
// evaluates them deterministically without OS calls so it can be unit-tested anywhere.

#include <string>
#include <vector>

#include "analyzer.h"

struct StartupItem {
    std::string name;
    std::string source;           // "HKCU Run", "HKLM Run", "Startup Folder"
    std::string commandRedacted;  // user profile path redacted for privacy
};

struct AuditFinding {
    std::string code;
    Urgency urgency = Urgency::Ok;
    std::string component;
    std::string title;
    std::string detail;
};

struct SystemAudit {
    long long uptimeSeconds = -1;       // -1 = unknown
    int secureBootEnabled = -1;         // -1 = unknown, 0 = off, 1 = on
    int tpmPresent = -1;                // -1 = unknown, 0 = no, 1 = yes
    int tpmReady = -1;                  // -1 = unknown, 0 = no, 1 = ready
    int defenderEnabled = -1;           // -1 = unknown, 0 = off, 1 = on
    int firewallEnabled = -1;           // -1 = unknown, 0 = off, 1 = on
    int pendingReboot = -1;             // -1 = unknown, 0 = no, 1 = yes
    int bitlockerSystemDrive = -1;      // -1 = unknown, 0 = off, 1 = protected
    bool elevated = false;
    int securityScore = 0;              // 0-100
    std::vector<StartupItem> startupApps;
    std::vector<AuditFinding> findings;
};

// Replaces C:\Users\<name> or /home/<name> with <USER> so personal usernames are not exposed.
std::string redactSensitivePaths(const std::string& text);

// Computes securityScore (0-100) and populates findings from raw audit fields + CPU/hardware checks.
void assessSystemAudit(SystemAudit& audit, const HardwareInfo& hw, const Assessment& assessment);
