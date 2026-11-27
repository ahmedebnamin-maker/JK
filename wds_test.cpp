// Thread test for WindowsDataSource using the fake Windows layer. Build with -fsanitize=thread to catch data races.
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>

#include "windows_data_source.h"

static int failures = 0;
static void check(bool ok, const char* what) { if (!ok) { ++failures; std::cout << "FAIL: " << what << "\n"; } }

int main() {
    using namespace std::chrono;
    const auto t0 = steady_clock::now();
    {
        WindowsDataSource src(milliseconds(10));
        std::this_thread::sleep_for(milliseconds(400));

        const LiveView v = src.live();
        check(v.available && v.history.size() >= 10, "sampler thread collects history");
        check(v.averagedSamples >= 10, "average covers the collected samples");
        const ProcessView p = src.processes(5);
        check(p.available && p.topByRam.size() == 5 && p.topByCpu.size() == 5, "process lists are filled and limited to topN");
        check(p.restrictedProcesses > 0 && !p.elevated, "restricted count and elevation flag come through");
        check(src.hardware().totalRamGB > 0, "hardware is cached");
        check(src.name() == "windows", "name");
        const DiskHealthView dh = src.diskHealth();
        check(dh.available && !dh.disks.empty(), "disk health is read by the sampler thread");

        // Many readers while the sampler thread writes: any race shows up under ThreadSanitizer.
        std::atomic<bool> go{true};
        std::vector<std::thread> readers;
        std::atomic<int> reads{0};
        for (int i = 0; i < 6; ++i) readers.emplace_back([&] { while (go) { src.live(); src.processes(3); ++reads; } });
        std::this_thread::sleep_for(milliseconds(500));
        go = false;
        for (auto& t : readers) t.join();
        check(reads > 50, "readers were not blocked by the sampler");

        // History is capped (about two minutes), not unbounded.
        check(src.live().history.size() <= 120, "history is capped at 120 samples");
    }   // destructor stops the thread here
    const auto took = duration_cast<milliseconds>(steady_clock::now() - t0).count();
    check(took < 3000, "destroying the data source stops the thread promptly");

    // Destroying immediately after creating (the thread may not have started a cycle) must not hang or crash.
    for (int i = 0; i < 20; ++i) { WindowsDataSource quick(milliseconds(1)); }
    const auto t1 = steady_clock::now();
    {
        WindowsDataSource slow(milliseconds(60000));   // a 60-second interval must not delay shutdown
    }
    check(duration_cast<milliseconds>(steady_clock::now() - t1).count() < 1000, "a long interval does not delay shutdown");

    std::cout << (failures == 0 ? "windows data source: all thread checks passed\n" : "windows data source: FAILURES\n");
    return failures == 0 ? 0 : 1;
}
