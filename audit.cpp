#include "audit_types.h"

#include <algorithm>
#include <cctype>

namespace {

std::string lowerStr(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

void addFinding(SystemAudit& a, const char* code, Urgency u, const char* component,
                std::string title, std::string detail) {
    AuditFinding f;
    f.code = code;
    f.urgency = u;
    f.component = component;
    f.title = std::move(title);
    f.detail = std::move(detail);
    a.findings.push_back(std::move(f));
}

}  // namespace

std::string redactSensitivePaths(const std::string& text) {
    std::string out = text;
    const std::string lower = lowerStr(out);

    // Replace Windows user profile segments: \users\<name> or /users/<name>
    std::size_t pos = 0;
    while (pos < out.size()) {
        const std::string curLower = lowerStr(out);
        std::size_t idx = curLower.find("\\users\\", pos);
        char sep = '\\';
        if (idx == std::string::npos) {
            idx = curLower.find("/users/", pos);
            sep = '/';
        }
        if (idx == std::string::npos) break;
        const std::size_t nameStart = idx + 7;
        std::size_t nameEnd = nameStart;
        while (nameEnd < out.size() && out[nameEnd] != '\\' && out[nameEnd] != '/' &&
               out[nameEnd] != '"' && out[nameEnd] != ' ') {
            ++nameEnd;
        }
        if (nameEnd > nameStart) {
            const std::string seg = lowerStr(out.substr(nameStart, nameEnd - nameStart));
            if (seg != "public" && seg != "default" && seg != "<user>") {
                out.replace(nameStart, nameEnd - nameStart, "<USER>");
                pos = idx + 7 + 6;
                continue;
            }
        }
        pos = nameStart;
        (void)sep;
    }

    // Replace POSIX /home/<name>
    pos = 0;
    while (pos < out.size()) {
        const std::string curLower = lowerStr(out);
        const std::size_t idx = curLower.find("/home/", pos);
        if (idx == std::string::npos) break;
        const std::size_t nameStart = idx + 6;
        std::size_t nameEnd = nameStart;
        while (nameEnd < out.size() && out[nameEnd] != '/' && out[nameEnd] != '"' && out[nameEnd] != ' ') {
            ++nameEnd;
        }
        if (nameEnd > nameStart && out.substr(nameStart, nameEnd - nameStart) != "<USER>") {
            out.replace(nameStart, nameEnd - nameStart, "<USER>");
            pos = nameStart + 6;
            continue;
        }
        pos = nameStart;
    }
    return out;
}

void assessSystemAudit(SystemAudit& audit, const HardwareInfo& /*hw*/, const Assessment& assessment) {
    audit.findings.clear();
    int score = 100;

    if (assessment.cpu.win11Support == 0) {
        score -= 25;
        addFinding(audit, "audit.win11_unsupported", Urgency::Now, "OS",
                   "CPU lacks official Windows 11 security baseline",
                   "Windows 10 reached end of free security updates in October 2025; consider upgrading hardware or running a supported OS.");
    }

    if (audit.defenderEnabled == 0) {
        score -= 25;
        addFinding(audit, "audit.defender_off", Urgency::Now, "Antivirus",
                   "Windows Defender real-time protection is disabled",
                   "Real-time malware protection appears turned off. Verify another trusted AV is active or re-enable Defender.");
    } else if (audit.defenderEnabled == 1) {
        addFinding(audit, "audit.defender_on", Urgency::Ok, "Antivirus",
                   "Windows Defender real-time protection is active",
                   "Real-time protection is enabled.");
    }

    if (audit.firewallEnabled == 0) {
        score -= 20;
        addFinding(audit, "audit.firewall_off", Urgency::Now, "Firewall",
                   "Windows Firewall is disabled on at least one profile",
                   "Turn on Windows Firewall for Private and Public networks to block unsolicited inbound connections.");
    } else if (audit.firewallEnabled == 1) {
        addFinding(audit, "audit.firewall_on", Urgency::Ok, "Firewall",
                   "Windows Firewall is enabled",
                   "Inbound firewall filtering is active.");
    }

    if (audit.secureBootEnabled == 0) {
        score -= 10;
        addFinding(audit, "audit.secure_boot_off", Urgency::Soon, "Firmware",
                   "Secure Boot is disabled",
                   "Enabling Secure Boot in UEFI firmware protects the boot chain from rootkits and is required by Windows 11.");
    } else if (audit.secureBootEnabled == 1) {
        addFinding(audit, "audit.secure_boot_on", Urgency::Ok, "Firmware",
                   "Secure Boot is enabled",
                   "UEFI Secure Boot is active.");
    }

    if (audit.tpmPresent == 0) {
        score -= 10;
        addFinding(audit, "audit.tpm_missing", Urgency::Soon, "TPM",
                   "TPM 2.0 was not detected",
                   "Enable PTT (Intel) or fTPM (AMD) in BIOS/UEFI if supported; TPM strengthens encryption and Windows 11 security.");
    } else if (audit.tpmPresent == 1 && audit.tpmReady == 0) {
        score -= 5;
        addFinding(audit, "audit.tpm_not_ready", Urgency::Soon, "TPM",
                   "TPM is present but not ready",
                   "Check Windows Security -> Device security -> Security processor details.");
    } else if (audit.tpmPresent == 1) {
        addFinding(audit, "audit.tpm_ready", Urgency::Ok, "TPM",
                   "TPM security processor is active",
                   "Hardware root-of-trust (TPM) is present and ready.");
    }

    if (audit.bitlockerSystemDrive == 0) {
        score -= 5;
        addFinding(audit, "audit.bitlocker_off", Urgency::Ok, "Encryption",
                   "System drive encryption (BitLocker) is not active",
                   "Device encryption protects your files if a laptop or drive is lost or stolen.");
    } else if (audit.bitlockerSystemDrive == 1) {
        addFinding(audit, "audit.bitlocker_on", Urgency::Ok, "Encryption",
                   "System drive is protected by BitLocker",
                   "Drive encryption is active.");
    }

    if (audit.pendingReboot == 1) {
        score -= 5;
        addFinding(audit, "audit.reboot_pending", Urgency::Soon, "Updates",
                   "A system restart is pending to finish updates",
                   "Restart Windows so queued security patches and driver updates take effect.");
    }

    if (audit.uptimeSeconds >= 14LL * 86400LL) {
        score -= 5;
        const long long days = audit.uptimeSeconds / 86400LL;
        addFinding(audit, "audit.uptime_long", Urgency::Soon, "Stability",
                   "Device has been running for " + std::to_string(days) + " days without a full restart",
                   "Fast Startup keeps kernel sessions alive across Shutdown; run a full Restart periodically to clear memory leaks and apply updates.");
    }

    if (audit.startupApps.size() >= 10) {
        score -= 5;
        addFinding(audit, "audit.startup_heavy", Urgency::Soon, "Startup",
                   std::to_string(audit.startupApps.size()) + " startup items configured",
                   "Many background startup apps slow boot time and consume RAM continuously.");
    }

    audit.securityScore = std::clamp(score, 0, 100);
}
