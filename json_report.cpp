#include "json_report.h"

#include <cmath>
#include <cstdio>
#include <ctime>
#include <sstream>

namespace {

std::string q(const std::string& s) { return "\"" + jsonEscape(s) + "\""; }

std::string num(double v, int decimals = 1) {
    if (!std::isfinite(v)) return "0";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.*f", decimals, v);
    return buf;
}

const char* storageName(StorageType t) {
    switch (t) {
        case StorageType::SSD: return "SSD";
        case StorageType::HDD: return "HDD";
        default: return "unknown";
    }
}

const char* urgencyKey(Urgency u) {
    switch (u) {
        case Urgency::Ok: return "ok";
        case Urgency::Soon: return "soon";
        default: return "now";
    }
}

const char* kindKey(BottleneckKind k) {
    switch (k) {
        case BottleneckKind::Cpu: return "cpu";
        case BottleneckKind::Memory: return "memory";
        case BottleneckKind::Storage: return "storage";
        case BottleneckKind::Network: return "network";
        default: return "none";
    }
}

}  // namespace

std::string jsonNumber(double v, int decimals) { return num(v, decimals); }

std::string isoTimeUtc(long long unixTime) {
    const std::time_t t = static_cast<std::time_t>(unixTime);
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &t);
#else
    gmtime_r(&t, &tm);
#endif
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%SZ", &tm);
    return buf;
}

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20 || c == 0x7F) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
        }
    }
    return out;
}

std::string toJson(const HardwareInfo& hw) {
    auto optInt = [](int v) { return v < 0 ? std::string("null") : std::to_string(v); };
    std::ostringstream o;
    o << "{\"cpuName\":" << q(hw.cpuName) << ",\"logicalProcessors\":" << hw.logicalProcessors
      << ",\"deviceModel\":" << q(hw.deviceModel) << ",\"motherboard\":" << q(hw.motherboard)
      << ",\"isLaptop\":" << (hw.isLaptop ? "true" : "false")
      << ",\"ram\":{\"totalGB\":" << num(hw.totalRamGB) << ",\"nominalGB\":" << nominalRamGB(hw.totalRamGB)
      << ",\"modules\":" << hw.ramModules << ",\"slots\":" << hw.ramSlotsTotal << ",\"speedMHz\":" << hw.ramSpeedMHz
      << ",\"type\":" << q(hw.ramType) << ",\"soldered\":" << (hw.ramLikelySoldered ? "true" : "false") << "}"
      << ",\"storage\":{\"drive\":" << q(hw.systemDrive) << ",\"totalGB\":" << num(hw.diskTotalGB)
      << ",\"freeGB\":" << num(hw.diskFreeGB) << ",\"type\":" << q(storageName(hw.storageType)) << "}"
      << ",\"volumes\":[";
    for (size_t i = 0; i < hw.volumes.size(); ++i) {
        const VolumeInfo& v = hw.volumes[i];
        if (i) o << ",";
        o << "{\"mount\":" << q(v.mount) << ",\"label\":" << q(v.label)
          << ",\"totalGB\":" << num(v.totalGB) << ",\"freeGB\":" << num(v.freeGB)
          << ",\"type\":" << q(storageName(v.type)) << "}";
    }
    o << "],\"battery\":{\"present\":" << (hw.battery.present ? "true" : "false")
      << ",\"acOnline\":" << (hw.battery.acOnline ? "true" : "false")
      << ",\"charging\":" << (hw.battery.charging ? "true" : "false")
      << ",\"chargePercent\":" << optInt(hw.battery.chargePercent)
      << ",\"estimatedMinutes\":" << optInt(hw.battery.estimatedMinutes)
      << ",\"designCapacityMWh\":" << optInt(hw.battery.designCapacityMWh)
      << ",\"fullChargeCapacityMWh\":" << optInt(hw.battery.fullChargeCapacityMWh)
      << ",\"healthPercent\":" << optInt(hw.battery.healthPercent)
      << ",\"cycleCount\":" << optInt(hw.battery.cycleCount) << "}"
      << ",\"screen\":{\"width\":" << hw.screenWidth << ",\"height\":" << hw.screenHeight
      << ",\"refreshHz\":" << hw.refreshHz << "}"
      << ",\"gpus\":[";
    for (size_t i = 0; i < hw.gpus.size(); ++i) {
        if (i) o << ",";
        o << "{\"name\":" << q(hw.gpus[i].name) << ",\"vramGB\":" << num(hw.gpus[i].vramGB, 2) << "}";
    }
    o << "]}";
    return o.str();
}

std::string toJson(const Assessment& a) {
    std::ostringstream o;
    o << "{\"useCase\":" << q(useCaseLabel(a.useCase)) << ",\"overallScore\":" << a.overallScore
      << ",\"verdict\":" << q(a.verdict) << ",\"performanceIndex\":" << a.performanceIndex
      << ",\"category\":" << q(a.category)
      << ",\"cpu\":{\"recognized\":" << (a.cpu.recognized ? "true" : "false") << ",\"vendor\":" << q(a.cpu.vendor)
      << ",\"family\":" << q(a.cpu.family) << ",\"generation\":" << q(a.cpu.generation)
      << ",\"releaseYear\":" << a.cpu.releaseYear << ",\"mobile\":" << (a.cpu.mobile ? "true" : "false")
      << ",\"socket\":" << q(a.cpu.socket) << "}"
      << ",\"scores\":{\"cpu\":" << a.cpuScore << ",\"gpu\":" << a.gpuScore << ",\"ram\":" << a.ramScore
      << ",\"storage\":" << a.storageScore << ",\"screen\":" << a.screenScore << "}"
      << ",\"fit\":{\"cpu\":" << a.cpuFit << ",\"gpu\":" << a.gpuFit << ",\"ram\":" << a.ramFit
      << ",\"storage\":" << a.storageFit << ",\"screen\":" << a.screenFit << "}"
      << ",\"fitByUseCase\":{\"office\":" << a.fitByUseCase[kOffice] << ",\"gaming\":" << a.fitByUseCase[kGaming]
      << ",\"creator\":" << a.fitByUseCase[kCreator] << ",\"developer\":" << a.fitByUseCase[kDeveloper] << "}"
      << ",\"liveUsed\":" << (a.liveUsed ? "true" : "false") << ",\"liveRamPercent\":" << num(a.liveRamPercent)
      << ",\"yearsLeft\":" << a.yearsLeft << ",\"limitingComponent\":" << q(a.limitingComponent)
      << ",\"primaryGpu\":" << q(a.primaryGpu) << ",\"hasDiscreteGpu\":" << (a.hasDiscreteGpu ? "true" : "false")
      << ",\"screenLabel\":" << q(a.screenLabel)
      << ",\"priceNote\":" << q(priceDisclaimer()) << ",\"advice\":[";
    for (size_t i = 0; i < a.advice.size(); ++i) {
        if (i) o << ",";
        o << "{\"code\":" << q(a.advice[i].code) << ",\"component\":" << q(a.advice[i].component) << ",\"urgency\":" << q(urgencyKey(a.advice[i].urgency))
          << ",\"text\":" << q(a.advice[i].text) << "}";
    }
    o << "],\"recommendations\":[";
    for (size_t i = 0; i < a.recommendations.size(); ++i) {
        const Recommendation& r = a.recommendations[i];
        if (i) o << ",";
        o << "{\"code\":" << q(r.code) << ",\"component\":" << q(r.component) << ",\"priority\":" << q(urgencyKey(r.priority))
          << ",\"title\":" << q(r.title) << ",\"detail\":" << q(r.detail) << ",\"examples\":" << q(r.examples)
          << ",\"priceMinUSD\":" << r.priceMinUSD << ",\"priceMaxUSD\":" << r.priceMaxUSD
          << ",\"extraYears\":" << r.extraYears << "}";
    }
    o << "]}";
    return o.str();
}

std::string toJson(const LiveStats& s) {
    std::ostringstream o;
    o << "{\"cpuPercent\":" << num(s.cpuPercent) << ",\"ramPercent\":" << num(s.ramPercent)
      << ",\"ramUsedGB\":" << num(s.ramUsedGB, 2) << ",\"diskUsedPercent\":" << num(s.diskUsedPercent)
      << ",\"downKBps\":" << num(s.downKBps) << ",\"upKBps\":" << num(s.upKBps) << "}";
    return o.str();
}

std::string toJson(const LiveDiagnosis& d) {
    std::ostringstream o;
    o << "{\"primary\":" << q(kindKey(d.primary)) << ",\"summary\":" << q(d.summary) << ",\"findings\":[";
    for (size_t i = 0; i < d.findings.size(); ++i) {
        const BottleneckFinding& f = d.findings[i];
        if (i) o << ",";
        o << "{\"kind\":" << q(kindKey(f.kind)) << ",\"component\":" << q(f.component)
          << ",\"urgency\":" << q(urgencyKey(f.urgency)) << ",\"title\":" << q(f.title)
          << ",\"detail\":" << q(f.detail) << ",\"action\":" << q(f.action) << "}";
    }
    o << "]}";
    return o.str();
}

std::string toJson(const std::vector<ProcessGroup>& groups) {
    std::ostringstream o;
    o << "[";
    for (size_t i = 0; i < groups.size(); ++i) {
        const ProcessGroup& g = groups[i];
        if (i) o << ",";
        o << "{\"name\":" << q(g.name) << ",\"count\":" << g.count << ",\"ramMB\":" << num(g.ramMB)
          << ",\"cpuPercent\":" << num(g.cpuPercent, 2)
          << ",\"restricted\":" << (g.anyRestricted ? "true" : "false") << "}";
    }
    o << "]";
    return o.str();
}

namespace {

void writeFolderJson(std::ostringstream& o, const FolderSize& f, int depth) {
    o << "{\"path\":" << q(f.path) << ",\"bytes\":" << f.bytes << ",\"files\":" << f.files;
    if (!f.children.empty() && depth < 4) {
        o << ",\"children\":[";
        for (size_t i = 0; i < f.children.size(); ++i) {
            if (i) o << ",";
            writeFolderJson(o, f.children[i], depth + 1);
        }
        o << "]";
    }
    o << "}";
}

}  // namespace

std::string toJson(const ScanResult& r) {
    std::ostringstream o;
    o << "{\"error\":" << q(r.error) << ",\"truncated\":" << (r.truncated ? "true" : "false")
      << ",\"seconds\":" << num(r.seconds) << ",\"totalBytes\":" << r.totalBytes << ",\"folders\":[";
    for (size_t i = 0; i < r.folders.size(); ++i) {
        if (i) o << ",";
        writeFolderJson(o, r.folders[i], 0);
    }
    o << "]}";
    return o.str();
}

std::string toJson(const std::vector<DiskHealth>& disks) {
    auto optInt = [](long long v) { return v < 0 ? std::string("null") : std::to_string(v); };
    std::ostringstream o;
    o << "[";
    for (size_t i = 0; i < disks.size(); ++i) {
        const DiskHealth& d = disks[i];
        if (i) o << ",";
        o << "{\"index\":" << d.index << ",\"model\":" << q(d.model) << ",\"bus\":" << q(d.bus)
          << ",\"sizeGB\":" << (d.sizeGB > 0 ? num(d.sizeGB) : std::string("null"))
          << ",\"smartAvailable\":" << (d.smartAvailable ? "true" : "false")
          << ",\"needsElevation\":" << (d.needsElevation ? "true" : "false")
          << ",\"status\":" << q(diskStatusKey(d.status)) << ",\"temperatureC\":" << optInt(d.temperatureC)
          << ",\"powerOnHours\":" << optInt(d.powerOnHours) << ",\"percentUsed\":" << optInt(d.percentUsed)
          << ",\"spareLeftPercent\":" << optInt(d.spareLeftPercent)
          << ",\"reallocatedSectors\":" << optInt(d.reallocatedSectors)
          << ",\"pendingSectors\":" << optInt(d.pendingSectors)
          << ",\"uncorrectableSectors\":" << optInt(d.uncorrectableSectors)
          << ",\"mediaErrors\":" << optInt(d.mediaErrors) << ",\"findings\":[";
        for (size_t j = 0; j < d.findings.size(); ++j) {
            if (j) o << ",";
            o << "{\"code\":" << q(d.findings[j].code) << ",\"urgency\":" << q(urgencyKey(d.findings[j].urgency))
              << ",\"text\":" << q(d.findings[j].text) << "}";
        }
        o << "]}";
    }
    o << "]";
    return o.str();
}

std::string toJson(const SystemAudit& a) {
    auto triState = [](int v) -> const char* {
        if (v == 1) return "true";
        if (v == 0) return "false";
        return "null";
    };
    std::ostringstream o;
    o << "{\"uptimeSeconds\":" << (a.uptimeSeconds < 0 ? std::string("null") : std::to_string(a.uptimeSeconds))
      << ",\"secureBootEnabled\":" << triState(a.secureBootEnabled)
      << ",\"tpmPresent\":" << triState(a.tpmPresent)
      << ",\"tpmReady\":" << triState(a.tpmReady)
      << ",\"defenderEnabled\":" << triState(a.defenderEnabled)
      << ",\"firewallEnabled\":" << triState(a.firewallEnabled)
      << ",\"pendingReboot\":" << triState(a.pendingReboot)
      << ",\"bitlockerSystemDrive\":" << triState(a.bitlockerSystemDrive)
      << ",\"elevated\":" << (a.elevated ? "true" : "false")
      << ",\"securityScore\":" << a.securityScore
      << ",\"startupApps\":[";
    for (size_t i = 0; i < a.startupApps.size(); ++i) {
        const StartupItem& s = a.startupApps[i];
        if (i) o << ",";
        o << "{\"name\":" << q(s.name) << ",\"source\":" << q(s.source)
          << ",\"command\":" << q(s.commandRedacted) << "}";
    }
    o << "],\"findings\":[";
    for (size_t i = 0; i < a.findings.size(); ++i) {
        const AuditFinding& f = a.findings[i];
        if (i) o << ",";
        o << "{\"code\":" << q(f.code) << ",\"urgency\":" << q(urgencyKey(f.urgency))
          << ",\"component\":" << q(f.component) << ",\"title\":" << q(f.title)
          << ",\"detail\":" << q(f.detail) << "}";
    }
    o << "]}";
    return o.str();
}

std::string toJson(const TrimSummary& t) {
    std::ostringstream o;
    o << "{\"ok\":" << (t.ok ? "true" : "false")
      << ",\"needsElevation\":" << (t.needsElevation ? "true" : "false")
      << ",\"trimmedCount\":" << t.trimmedCount
      << ",\"failedCount\":" << t.failedCount
      << ",\"beforeMB\":" << num(t.beforeMB)
      << ",\"afterMB\":" << num(t.afterMB)
      << ",\"freedMB\":" << num(t.freedMB)
      << ",\"target\":" << q(t.target)
      << ",\"message\":" << q(t.message) << "}";
    return o.str();
}

std::string toJson(const SimulationResult& s) {
    const long long minLocal = static_cast<long long>(s.estimatedCostMinUSD * s.usdToLocalRate + 0.5);
    const long long maxLocal = static_cast<long long>(s.estimatedCostMaxUSD * s.usdToLocalRate + 0.5);
    std::ostringstream o;
    o << "{\"current\":" << toJson(s.current)
      << ",\"simulated\":" << toJson(s.simulated)
      << ",\"deltas\":{\"overall\":" << s.overallDelta
      << ",\"performance\":" << s.performanceDelta
      << ",\"yearsLeft\":" << s.yearsLeftDelta
      << ",\"cpuFit\":" << s.cpuFitDelta
      << ",\"gpuFit\":" << s.gpuFitDelta
      << ",\"ramFit\":" << s.ramFitDelta
      << ",\"storageFit\":" << s.storageFitDelta
      << ",\"screenFit\":" << s.screenFitDelta << "}"
      << ",\"estimatedCostMinUSD\":" << s.estimatedCostMinUSD
      << ",\"estimatedCostMaxUSD\":" << s.estimatedCostMaxUSD
      << ",\"currencyCode\":" << q(s.currencyCode)
      << ",\"usdToLocalRate\":" << num(s.usdToLocalRate, 2)
      << ",\"estimatedCostMinLocal\":" << minLocal
      << ",\"estimatedCostMaxLocal\":" << maxLocal
      << ",\"changes\":[";
    for (size_t i = 0; i < s.changes.size(); ++i) {
        const SimulationPartCost& c = s.changes[i];
        if (i) o << ",";
        o << "{\"component\":" << q(c.component) << ",\"description\":" << q(c.description)
          << ",\"minUSD\":" << c.minUSD << ",\"maxUSD\":" << c.maxUSD << "}";
    }
    o << "],\"summary\":" << q(s.summary) << "}";
    return o.str();
}

std::string toJson(const HardwareCatalog& c) {
    std::ostringstream o;
    o << "{\"cpus\":[";
    for (size_t i = 0; i < c.cpus.size(); ++i) {
        if (i) o << ",";
        o << "{\"name\":" << q(c.cpus[i].name) << ",\"label\":" << q(c.cpus[i].label)
          << ",\"approxUSD\":" << c.cpus[i].approxUSD << "}";
    }
    o << "],\"gpus\":[";
    for (size_t i = 0; i < c.gpus.size(); ++i) {
        if (i) o << ",";
        o << "{\"name\":" << q(c.gpus[i].name) << ",\"score\":" << c.gpus[i].score
          << ",\"year\":" << c.gpus[i].year << ",\"discrete\":" << (c.gpus[i].discrete ? "true" : "false")
          << ",\"approxUSD\":" << c.gpus[i].approxUSD << "}";
    }
    o << "],\"ramTiersGB\":[";
    for (size_t i = 0; i < c.ramTiersGB.size(); ++i) {
        if (i) o << ",";
        o << c.ramTiersGB[i];
    }
    o << "],\"ssdTiersGB\":[";
    for (size_t i = 0; i < c.ssdTiersGB.size(); ++i) {
        if (i) o << ",";
        o << c.ssdTiersGB[i];
    }
    o << "]}";
    return o.str();
}

std::string toJson(const Report& r) {
    std::ostringstream o;
    o << "{\"schemaVersion\":" << kSchemaVersion << ",\"generatedAt\":" << q(isoTimeUtc(r.generatedAtUnix))
      << ",\"dataSource\":" << q(r.dataSource) << ",\"device\":" << toJson(r.hw) << ",\"assessment\":" << toJson(r.assessment)
      << ",\"live\":" << toJson(r.live) << ",\"diagnosis\":" << toJson(r.diagnosis)
      << ",\"topByRam\":" << toJson(r.topByRam) << ",\"topByCpu\":" << toJson(r.topByCpu)
      << ",\"sampleSeconds\":" << r.sampleSeconds << ",\"elevated\":" << (r.elevated ? "true" : "false")
      << ",\"restrictedProcesses\":" << r.restrictedProcesses << ",\"disks\":" << toJson(r.disks);
    if (r.hasAudit) o << ",\"audit\":" << toJson(r.audit);
    o << "}";
    return o.str();
}
