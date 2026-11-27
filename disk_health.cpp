#include "disk_health.h"

namespace {

constexpr std::size_t kAtaEntries = 30;
constexpr std::size_t kAtaEntrySize = 12;
constexpr std::size_t kAtaHeader = 2;
constexpr std::size_t kAtaNeeded = kAtaHeader + kAtaEntries * kAtaEntrySize;   // 362 bytes are used of the 512
constexpr std::size_t kNvmeNeeded = 176;                                       // bytes used of the 512
constexpr long long kMaxHours = 1000000;                                        // ~114 years: more is garbage

std::uint64_t le(const std::uint8_t* p, int bytes) {
    std::uint64_t v = 0;
    for (int i = bytes - 1; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

// 128-bit little-endian counter -> number, or -1 if it does not fit a sane range.
long long counter128(const std::uint8_t* p) {
    if (le(p + 8, 8) != 0) return -1;
    const std::uint64_t low = le(p, 8);
    return low > static_cast<std::uint64_t>(kMaxHours) * 1000ULL ? -1 : static_cast<long long>(low);
}

bool validTemp(int c) { return c >= 1 && c <= 119; }

void add(DiskHealth& d, const char* code, Urgency u, const char* text) {
    DiskFinding f;
    f.code = code;
    f.urgency = u;
    f.text = text;
    d.findings.push_back(f);
}

}  // namespace

bool parseAtaSmart(const std::uint8_t* attributes, std::size_t attributesLen,
                   const std::uint8_t* thresholds, std::size_t thresholdsLen, DiskHealth& out) {
    if (!attributes || attributesLen < kAtaNeeded) return false;

    std::uint8_t threshold[256] = {};   // 0 = unknown
    if (thresholds && thresholdsLen >= kAtaNeeded) {
        for (std::size_t i = 0; i < kAtaEntries; ++i) {
            const std::uint8_t* p = thresholds + kAtaHeader + i * kAtaEntrySize;
            threshold[p[0]] = p[1];
        }
    }

    bool any = false, failing = false;
    int temp190 = -1, temp194 = -1;
    int ssdWearRemaining = -1;
    long long hours = -1, reallocated = -1, pending = -1, uncorrectable = -1;
    for (std::size_t i = 0; i < kAtaEntries; ++i) {
        const std::uint8_t* p = attributes + kAtaHeader + i * kAtaEntrySize;
        const unsigned id = p[0];
        if (id == 0) continue;
        any = true;
        const bool preFail = (p[1] & 0x01) != 0;
        const unsigned current = p[3];
        const std::uint64_t raw = le(p + 5, 6);
        // A threshold of 0, 254 and 255 means "none / special": ignored, so we never raise a false alarm.
        // A current value outside 1..253 is not a real reading.
        const unsigned t = threshold[id];
        if (preFail && t >= 1 && t <= 253 && current >= 1 && current <= 253 && current <= t) failing = true;

        switch (id) {
            case 5:   reallocated = static_cast<long long>(raw & 0xFFFFFFFFULL); break;
            case 9: {
                const long long h = static_cast<long long>(raw & 0xFFFFFFFFULL);
                hours = h <= kMaxHours ? h : -1;
                break;
            }
            case 177:
            case 231:
            case 233:
                // Common SATA SSD remaining-life / media-wearout indicators (normalized 100 down to 1).
                if (ssdWearRemaining < 0 && current >= 1 && current <= 100) {
                    ssdWearRemaining = static_cast<int>(current);
                }
                break;
            case 190: temp190 = static_cast<int>(raw & 0xFF); break;
            case 194: temp194 = static_cast<int>(raw & 0xFF); break;
            case 197: pending = static_cast<long long>(raw & 0xFFFFFFFFULL); break;
            case 198: uncorrectable = static_cast<long long>(raw & 0xFFFFFFFFULL); break;
            default: break;
        }
    }
    if (!any) return false;   // an all-zero table is what a drive that does not really support SMART returns

    out.smartAvailable = true;
    out.smartFailing = failing;
    out.powerOnHours = hours;
    if (ssdWearRemaining >= 0) out.percentUsed = 100 - ssdWearRemaining;
    out.reallocatedSectors = reallocated;
    out.pendingSectors = pending;
    out.uncorrectableSectors = uncorrectable;
    out.temperatureC = validTemp(temp194) ? temp194 : (validTemp(temp190) ? temp190 : -1);
    return true;
}

bool parseNvmeHealthLog(const std::uint8_t* log, std::size_t len, DiskHealth& out) {
    if (!log || len < kNvmeNeeded) return false;

    out.smartAvailable = true;
    out.nvmeCriticalWarning = log[0];
    const int kelvin = static_cast<int>(le(log + 1, 2));
    out.temperatureC = (kelvin >= 274 && kelvin <= 423) ? kelvin - 273 : -1;
    out.spareLeftPercent = log[3] <= 100 ? log[3] : -1;
    out.spareThresholdPercent = log[4] <= 100 ? log[4] : -1;
    out.percentUsed = log[5];
    out.powerOnHours = counter128(log + 128);
    if (out.powerOnHours > kMaxHours) out.powerOnHours = -1;
    out.mediaErrors = counter128(log + 160);
    return true;
}

void assessDiskHealth(DiskHealth& d) {
    d.findings.clear();
    if (!d.smartAvailable) {
        d.status = DiskStatus::Unknown;
        if (d.needsElevation) {
            add(d, "disk.needs_admin", Urgency::Ok, "Health data needs Administrator rights. Run with --elevate to read it.");
        } else {
            add(d, "disk.smart_unavailable", Urgency::Ok,
                "This drive does not report health data (common for USB enclosures and some RAID setups).");
        }
        return;
    }

    bool bad = false, warn = false;
    if (d.smartFailing) {
        bad = true;
        add(d, "disk.smart_failing", Urgency::Now,
            "The drive reports that it is failing (a SMART threshold was crossed). Back up your files now and plan to replace it.");
    }
    const bool spareLow = (d.nvmeCriticalWarning & 0x01) != 0 ||
                          (d.spareLeftPercent >= 0 && d.spareThresholdPercent >= 0 && d.spareLeftPercent < d.spareThresholdPercent);
    if (spareLow) {
        bad = true;
        add(d, "disk.spare_low", Urgency::Now, "The drive has almost no spare capacity left. Back up your files now and replace it.");
    }
    if ((d.nvmeCriticalWarning & 0x3C) != 0) {   // reliability degraded, read-only mode, backup failure
        bad = true;
        add(d, "disk.critical_warning", Urgency::Now, "The drive raised a critical warning (reduced reliability or read-only mode). Back up your files now.");
    }
    if (d.percentUsed >= 100) {
        bad = true;
        add(d, "disk.wear_exhausted", Urgency::Now, "The drive has used up its rated lifetime. It may still work, but back up and replace it soon.");
    } else if (d.percentUsed >= 80) {
        warn = true;
        add(d, "disk.wear_high", Urgency::Soon, "The drive has used most of its rated lifetime. Plan a replacement and keep backups.");
    }
    if (d.mediaErrors > 0) {
        warn = true;
        add(d, "disk.media_errors", Urgency::Soon, "The drive has logged data-integrity errors. Back up important files.");
    }
    if (d.reallocatedSectors > 0) {
        warn = true;
        add(d, "disk.reallocated", Urgency::Soon, "The drive has replaced damaged sectors. A few can be normal, but watch it and keep backups.");
    }
    if (d.pendingSectors > 0) {
        warn = true;
        add(d, "disk.pending_sectors", Urgency::Soon, "The drive has sectors it cannot read reliably yet. Back up important files.");
    }
    if (d.uncorrectableSectors > 0) {
        warn = true;
        add(d, "disk.uncorrectable", Urgency::Soon, "The drive found sectors it could not fix. Back up important files.");
    }
    if (d.temperatureC >= 70 || (d.nvmeCriticalWarning & 0x02) != 0) {
        warn = true;
        add(d, "disk.temp_high", Urgency::Now, "The drive is running too hot. Check the airflow around it.");
    }

    if (bad) {
        d.status = DiskStatus::Bad;
    } else if (warn) {
        d.status = DiskStatus::Warning;
    } else {
        d.status = DiskStatus::Good;
        add(d, "disk.ok", Urgency::Ok, "The drive reports no problems. This is not a guarantee: keep backups of important files.");
    }
}

const char* diskStatusKey(DiskStatus s) {
    switch (s) {
        case DiskStatus::Good: return "good";
        case DiskStatus::Warning: return "warning";
        case DiskStatus::Bad: return "bad";
        default: return "unknown";
    }
}
