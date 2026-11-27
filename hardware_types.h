#pragma once
// Plain data structures shared by the monitor (Windows-only code) and the
// analyzer (pure C++ logic). No Windows headers here on purpose.

#include <string>
#include <vector>

enum class StorageType { Unknown, SSD, HDD };

struct GpuInfo {
    std::string name;
    double vramGB = 0.0;   // dedicated video memory
};

struct VolumeInfo {
    std::string mount;     // e.g. "C:", "D:"
    std::string label;     // volume name, if any
    double totalGB = 0.0;
    double freeGB = 0.0;
    StorageType type = StorageType::Unknown;
};

struct BatteryInfo {
    bool present = false;
    bool acOnline = true;
    bool charging = false;
    int chargePercent = -1;          // 0-100, -1 = unknown
    int estimatedMinutes = -1;       // remaining runtime, -1 = unknown / on AC
    int designCapacityMWh = -1;
    int fullChargeCapacityMWh = -1;
    int healthPercent = -1;          // full / design * 100
    int cycleCount = -1;
};

// Static information: read once at startup.
struct HardwareInfo {
    std::string cpuName;
    int logicalProcessors = 0;
    double totalRamGB = 0.0;

    // System / motherboard identity from SMBIOS (optional, empty = unknown).
    std::string deviceModel;
    std::string motherboard;

    // RAM details (from SMBIOS). All optional: 0 / empty = unknown.
    int ramModules = 0;              // installed sticks (or soldered chips reported as modules)
    int ramSlotsTotal = 0;           // total memory slots the firmware reports (0 = unknown)
    int ramSpeedMHz = 0;             // configured speed in MT/s (what the RAM actually runs at)
    std::string ramType;             // "DDR3", "DDR4", "DDR5", "LPDDR5" ... (empty = unknown)
    bool ramLikelySoldered = false;  // LPDDR or on-board chips: cannot be upgraded

    std::string systemDrive = "C:"; // the drive Windows is installed on
    double diskTotalGB = 0.0;       // system drive
    double diskFreeGB = 0.0;
    StorageType storageType = StorageType::Unknown;
    std::vector<VolumeInfo> volumes; // all fixed local drives
    int screenWidth = 0;
    int screenHeight = 0;
    int refreshHz = 0;
    bool isLaptop = false;
    BatteryInfo battery;
    std::vector<GpuInfo> gpus;
};

// Live information: read every second.
struct LiveStats {
    double cpuPercent = 0.0;
    double ramPercent = 0.0;
    double ramUsedGB = 0.0;
    double diskUsedPercent = 0.0;
    double downKBps = 0.0;
    double upKBps = 0.0;
};
