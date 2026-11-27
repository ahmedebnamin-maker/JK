#pragma once
// Reads the SMART health of every physical drive. Windows only (disk_health_reader.cpp); the fake layer
// provides a stand-in for tests. READ-ONLY: it only sends query commands, never writes to a drive.
#include <vector>

#include "disk_health.h"

std::vector<DiskHealth> readDiskHealthWindows();   // never throws on drive errors; a drive it cannot read is "unknown"
