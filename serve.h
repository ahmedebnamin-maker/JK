#pragma once
// Starts the local API: makes a fresh secret token, binds 127.0.0.1, prints how to reach it and
// waits for Ctrl+C. Works with any IDataSource, so it runs the same with real or demo data.

#include "data_source.h"

struct ServeOptions {
    int port = 8787;   // 0 = pick a free port
};

int runServer(IDataSource& source, const ServeOptions& options);   // returns a process exit code
