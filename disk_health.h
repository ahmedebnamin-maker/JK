#pragma once
// Disk health from SMART data. Pure C++ (no Windows headers): the parsers take raw bytes, so they are tested
// on any OS, including with random garbage. The Windows code that fetches the bytes is disk_health_reader.cpp.
//
// Everything here is READ-ONLY information. A "good" result is not a guarantee: keep backups.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "analyzer.h"   // Urgency

enum class DiskStatus { Unknown, Good, Warning, Bad };

struct DiskFinding {
    std::string code;                  // stable key for translation, e.g. "disk.smart_failing"
    Urgency urgency = Urgency::Ok;
    std::string text;                  // English fallback
};

// One physical drive. For every number, -1 (or 0 for sizeGB) means "the drive did not tell us".
struct DiskHealth {
    int index = 0;                     // Windows PhysicalDrive number
    std::string model;
    std::string bus;                   // "NVMe", "SATA", "USB", "RAID", "SAS", "Other"
    double sizeGB = 0.0;
    bool smartAvailable = false;       // health data was read
    bool needsElevation = false;       // it could not be read, and Administrator rights may fix that
    DiskStatus status = DiskStatus::Unknown;
    int temperatureC = -1;
    long long powerOnHours = -1;
    int percentUsed = -1;              // NVMe wear: 0-100 (above 100 = past the rated life)
    int spareLeftPercent = -1;         // NVMe available spare
    int spareThresholdPercent = -1;    // NVMe: below this the drive raises a critical warning
    long long reallocatedSectors = -1; // SATA attribute 5
    long long pendingSectors = -1;     // SATA attribute 197
    long long uncorrectableSectors = -1;  // SATA attribute 198
    long long mediaErrors = -1;        // NVMe media and data integrity errors
    int nvmeCriticalWarning = 0;       // NVMe critical-warning bit field
    bool smartFailing = false;         // SATA: a pre-failure attribute is at or below its threshold
    std::vector<DiskFinding> findings;
};

struct DiskHealthView {
    bool available = false;            // false until the first reading exists
    std::vector<DiskHealth> disks;
};

// SATA: `attributes` is the 512-byte SMART READ DATA block, `thresholds` the optional 512-byte READ THRESHOLDS
// block (null = unknown, then a failing attribute cannot be detected). Returns false if the data is unusable.
bool parseAtaSmart(const std::uint8_t* attributes, std::size_t attributesLen,
                   const std::uint8_t* thresholds, std::size_t thresholdsLen, DiskHealth& out);

// NVMe: the 512-byte SMART / Health Information log page (log id 02h). Returns false if it is too short.
bool parseNvmeHealthLog(const std::uint8_t* log, std::size_t len, DiskHealth& out);

// Fills `status` and `findings` from the numbers already in `d`. Safe to call again.
void assessDiskHealth(DiskHealth& d);

const char* diskStatusKey(DiskStatus s);   // "unknown" | "good" | "warning" | "bad"
