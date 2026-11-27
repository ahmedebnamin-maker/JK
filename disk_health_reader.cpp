// Windows only. READ-ONLY: this file sends query commands (device properties, SMART READ, NVMe log page 02h)
// and nothing else. It never writes to a drive, never enables or disables SMART, never starts a self-test.
// It must be built and tried on Windows: the raw bytes it fetches are decoded by disk_health.cpp (tested on Linux).
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "disk_health_reader.h"

namespace {

constexpr int kMaxDrives = 16;                 // PhysicalDrive0 .. PhysicalDrive15
constexpr DWORD kSmartBlock = 512;
constexpr BYTE kSmartReadAttributes = 0xD0;
constexpr BYTE kSmartReadThresholds = 0xD1;
constexpr DWORD kNvmeHealthLogPage = 0x02;

HANDLE openDrive(int index, DWORD access) {
    char path[64];
    std::snprintf(path, sizeof(path), "\\\\.\\PhysicalDrive%d", index);
    return CreateFileA(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
}

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) s.pop_back();
    std::size_t start = 0;
    while (start < s.size() && s[start] == ' ') ++start;
    return s.substr(start);
}

// Model name, bus and "is it removable / virtual" from the device descriptor. Needs no Administrator rights.
bool queryDescriptor(HANDLE h, std::string& model, std::string& bus, bool& skip) {
    STORAGE_PROPERTY_QUERY query = {};
    query.PropertyId = StorageDeviceProperty;
    query.QueryType = PropertyStandardQuery;

    std::vector<BYTE> buf(1024, 0);
    DWORD returned = 0;
    if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof(query), buf.data(),
                         static_cast<DWORD>(buf.size()), &returned, nullptr)) {
        return false;
    }
    if (returned < sizeof(STORAGE_DEVICE_DESCRIPTOR)) return false;
    const STORAGE_DEVICE_DESCRIPTOR* desc = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(buf.data());

    std::string vendor, product;
    if (desc->VendorIdOffset > 0 && desc->VendorIdOffset < returned) {
        const char* s = reinterpret_cast<const char*>(buf.data()) + desc->VendorIdOffset;
        vendor = trim(std::string(s, strnlen(s, returned - desc->VendorIdOffset)));
    }
    if (desc->ProductIdOffset > 0 && desc->ProductIdOffset < returned) {
        const char* s = reinterpret_cast<const char*>(buf.data()) + desc->ProductIdOffset;
        product = trim(std::string(s, strnlen(s, returned - desc->ProductIdOffset)));
    }
    model = trim(vendor.empty() ? product : vendor + " " + product);

    switch (desc->BusType) {
        case BusTypeNvme: bus = "NVMe"; break;
        case BusTypeSata:
        case BusTypeAta: bus = "SATA"; break;
        case BusTypeUsb: bus = "USB"; break;
        case BusTypeRAID: bus = "RAID"; break;
        case BusTypeSas: bus = "SAS"; break;
        default: bus = "Other"; break;
    }
    // Card readers and mounted virtual disks (VHD, ISO) are not drives worth reporting.
    skip = desc->RemovableMedia != 0 || desc->BusType == BusTypeVirtual || desc->BusType == BusTypeFileBackedVirtual;
    return true;
}

// Size needs read access to the drive, so it is simply left out when that is not allowed.
double queryLengthGB(HANDLE h) {
    GET_LENGTH_INFORMATION info = {};
    DWORD returned = 0;
    if (!DeviceIoControl(h, IOCTL_DISK_GET_LENGTH_INFO, nullptr, 0, &info, sizeof(info), &returned, nullptr)) return 0.0;
    return static_cast<double>(info.Length.QuadPart) / (1024.0 * 1024.0 * 1024.0);
}

// NVMe: SMART / Health Information log page. true = `log` holds 512 valid bytes.
bool readNvmeLog(HANDLE h, std::vector<BYTE>& log) {
    const DWORD total = static_cast<DWORD>(offsetof(STORAGE_PROPERTY_QUERY, AdditionalParameters) +
                                           sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA) + kSmartBlock);
    std::vector<BYTE> buf(total, 0);
    STORAGE_PROPERTY_QUERY* query = reinterpret_cast<STORAGE_PROPERTY_QUERY*>(buf.data());
    STORAGE_PROTOCOL_SPECIFIC_DATA* in = reinterpret_cast<STORAGE_PROTOCOL_SPECIFIC_DATA*>(query->AdditionalParameters);
    query->PropertyId = StorageDeviceProtocolSpecificProperty;
    query->QueryType = PropertyStandardQuery;
    in->ProtocolType = ProtocolTypeNvme;
    in->DataType = NVMeDataTypeLogPage;
    in->ProtocolDataRequestValue = kNvmeHealthLogPage;
    in->ProtocolDataRequestSubValue = 0;
    in->ProtocolDataOffset = sizeof(STORAGE_PROTOCOL_SPECIFIC_DATA);
    in->ProtocolDataLength = kSmartBlock;

    DWORD returned = 0;
    if (!DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, buf.data(), total, buf.data(), total, &returned, nullptr)) return false;

    const STORAGE_PROTOCOL_DATA_DESCRIPTOR* out = reinterpret_cast<const STORAGE_PROTOCOL_DATA_DESCRIPTOR*>(buf.data());
    if (returned < sizeof(STORAGE_PROTOCOL_DATA_DESCRIPTOR) || out->Version != sizeof(STORAGE_PROTOCOL_DATA_DESCRIPTOR) ||
        out->Size != sizeof(STORAGE_PROTOCOL_DATA_DESCRIPTOR)) {
        return false;
    }
    const STORAGE_PROTOCOL_SPECIFIC_DATA& data = out->ProtocolSpecificData;
    if (data.ProtocolDataLength < kSmartBlock) return false;
    // Where the log bytes start, measured from the start of the buffer. Never read past what was returned.
    const std::size_t start = offsetof(STORAGE_PROTOCOL_DATA_DESCRIPTOR, ProtocolSpecificData) + data.ProtocolDataOffset;
    if (start + kSmartBlock > returned || start + kSmartBlock > buf.size()) return false;
    log.assign(buf.begin() + start, buf.begin() + start + kSmartBlock);
    return true;
}

// SATA: one SMART command (READ DATA or READ THRESHOLDS). Needs a handle opened with read+write access
// (Administrator), because Windows demands it for this request, even though the command only reads.
bool readAtaBlock(HANDLE h, int driveIndex, BYTE feature, std::vector<BYTE>& block) {
    SENDCMDINPARAMS in = {};
    in.cBufferSize = kSmartBlock;
    in.irDriveRegs.bFeaturesReg = feature;
    in.irDriveRegs.bSectorCountReg = 1;
    in.irDriveRegs.bSectorNumberReg = 1;
    in.irDriveRegs.bCylLowReg = 0x4F;     // SMART signature
    in.irDriveRegs.bCylHighReg = 0xC2;
    in.irDriveRegs.bDriveHeadReg = 0xA0;
    in.irDriveRegs.bCommandReg = 0xB0;    // SMART command
    in.bDriveNumber = static_cast<BYTE>(driveIndex);

    const DWORD need = static_cast<DWORD>(offsetof(SENDCMDOUTPARAMS, bBuffer) + kSmartBlock);
    std::vector<BYTE> out(need, 0);
    DWORD returned = 0;
    if (!DeviceIoControl(h, SMART_RCV_DRIVE_DATA, &in, sizeof(in) - 1, out.data(), need, &returned, nullptr)) return false;
    if (returned < need) return false;
    const SENDCMDOUTPARAMS* o = reinterpret_cast<const SENDCMDOUTPARAMS*>(out.data());
    if (o->DriverStatus.bDriverError != 0) return false;
    block.assign(out.begin() + offsetof(SENDCMDOUTPARAMS, bBuffer), out.end());
    return true;
}

}  // namespace

std::vector<DiskHealth> readDiskHealthWindows() {
    std::vector<DiskHealth> result;
    for (int i = 0; i < kMaxDrives; ++i) {
        bool denied = false;
        HANDLE h = openDrive(i, GENERIC_READ | GENERIC_WRITE);
        const bool full = (h != INVALID_HANDLE_VALUE);
        if (!full) {
            const DWORD err = GetLastError();
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) continue;   // no such drive number
            denied = (err == ERROR_ACCESS_DENIED);
            h = openDrive(i, 0);   // query-only handle: enough for the model name
        }
        if (h == INVALID_HANDLE_VALUE) continue;

        DiskHealth d;
        d.index = i;
        bool skip = false;
        if (!queryDescriptor(h, d.model, d.bus, skip) || skip) {
            CloseHandle(h);
            continue;
        }
        if (d.model.empty()) d.model = "Drive " + std::to_string(i);
        d.sizeGB = queryLengthGB(h);

        bool ok = false;
        if (d.bus == "NVMe") {
            std::vector<BYTE> log;
            ok = readNvmeLog(h, log) && parseNvmeHealthLog(log.data(), log.size(), d);
        } else if (full) {
            std::vector<BYTE> attrs, thresholds;
            if (readAtaBlock(h, i, kSmartReadAttributes, attrs)) {
                if (!readAtaBlock(h, i, kSmartReadThresholds, thresholds)) thresholds.clear();
                ok = parseAtaSmart(attrs.data(), attrs.size(), thresholds.empty() ? nullptr : thresholds.data(),
                                   thresholds.size(), d);
            }
        }
        d.needsElevation = !ok && !full && denied;
        assessDiskHealth(d);
        result.push_back(d);
        CloseHandle(h);
    }
    return result;
}
