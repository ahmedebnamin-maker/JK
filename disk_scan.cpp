#include "disk_scan.h"

#include <algorithm>
#include <chrono>
#include <filesystem>

namespace fs = std::filesystem;

namespace {

std::string toUtf8(const fs::path& p) {
    const auto u = p.u8string();   // std::string (C++17) or std::u8string (C++20)
    return std::string(u.begin(), u.end());
}

// UTF-8 text -> path. The project is C++17, where u8path() is the right call;
// u8path() is deprecated in C++20, so use the char8_t overload there.
fs::path pathFromUtf8(const std::string& s) {
#if (defined(__cplusplus) && __cplusplus >= 202002L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 202002L)
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
#else
    return fs::u8path(s);
#endif
}

constexpr unsigned long long kMaxEntries = 5000000ULL;   // safety cap

struct Budget {
    std::chrono::steady_clock::time_point deadline;
    unsigned long long entries = 0;
    bool stop = false;

    bool tick() {
        if (stop) return false;
        if ((++entries & 0x1FF) == 0 && std::chrono::steady_clock::now() > deadline) stop = true;
        if (entries > kMaxEntries) stop = true;
        return !stop;
    }
};

// Adds up the sizes of all regular files below `dir`, optionally building a nested tree up to `treeDepthLeft`.
void sumDirectory(const fs::path& dir, int maxDepth, Budget& b, FolderSize& out,
                  int treeDepthLeft, std::size_t topPerLevel) {
    if (treeDepthLeft > 1 && maxDepth > 0) {
        std::error_code ec;
        fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
        if (!ec) {
            FolderSize loose;
            loose.path = toUtf8(dir) + " (files directly inside)";
            for (const fs::directory_iterator end; it != end;) {
                if (!b.tick()) break;
                std::error_code e2;
                const fs::file_status st = it->symlink_status(e2);
                if (!e2) {
                    if (fs::is_directory(st)) {
                        FolderSize child;
                        child.path = toUtf8(it->path());
                        sumDirectory(it->path(), maxDepth - 1, b, child, treeDepthLeft - 1, topPerLevel);
                        out.bytes += child.bytes;
                        out.files += child.files;
                        out.children.push_back(std::move(child));
                    } else if (fs::is_regular_file(st)) {
                        const auto sz = it->file_size(e2);
                        if (!e2) {
                            loose.bytes += sz;
                            loose.files += 1;
                            out.bytes += sz;
                            out.files += 1;
                        }
                    }
                }
                std::error_code e3;
                it.increment(e3);
                if (e3) break;
            }
            if (loose.files > 0) out.children.push_back(std::move(loose));
            std::sort(out.children.begin(), out.children.end(),
                      [](const FolderSize& a, const FolderSize& c) { return a.bytes > c.bytes; });
            if (topPerLevel > 0 && out.children.size() > topPerLevel) out.children.resize(topPerLevel);
            return;
        }
    }

    std::error_code ec;
    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator end;
    if (ec) return;
    while (it != end) {
        if (!b.tick()) return;
        std::error_code e2;
        const fs::file_status st = it->symlink_status(e2);
        if (!e2) {
            if (fs::is_regular_file(st)) {
                const auto sz = it->file_size(e2);
                if (!e2) {
                    out.bytes += sz;
                    out.files += 1;
                }
            } else if (fs::is_directory(st)) {
                // Real directories only: symlinks and junctions report another file type.
                if (it.depth() >= maxDepth) it.disable_recursion_pending();
            } else {
                it.disable_recursion_pending();
            }
        }
        std::error_code e3;
        it.increment(e3);
        if (e3) break;
    }
}

}  // namespace

ScanResult scanLargestFolders(const std::string& rootUtf8, std::size_t topN,
                              double timeLimitSeconds, int maxDepth, int treeDepth) {
    ScanResult res;
    const auto start = std::chrono::steady_clock::now();
    Budget b;
    b.deadline = start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                             std::chrono::duration<double>(timeLimitSeconds));

    std::error_code ec;
    const fs::path root = pathFromUtf8(rootUtf8);
    const fs::file_status rootSt = fs::symlink_status(root, ec);
    if (ec || fs::is_symlink(rootSt) || !fs::is_directory(rootSt)) {
        res.error = "Not a readable local folder: " + rootUtf8;
        return res;
    }

    fs::directory_iterator top(root, fs::directory_options::skip_permission_denied, ec);
    if (ec) {
        res.error = "Cannot read folder: " + rootUtf8;
        return res;
    }

    const int clampedTreeDepth = std::clamp(treeDepth, 1, 3);
    const std::size_t childCap = topN > 0 ? std::min<std::size_t>(topN, 12) : 10;

    FolderSize looseFiles;
    looseFiles.path = toUtf8(root) + " (files directly inside)";
    for (const fs::directory_iterator end; top != end;) {
        if (!b.tick()) break;
        std::error_code e2;
        const fs::file_status st = top->symlink_status(e2);
        if (!e2) {
            if (fs::is_directory(st)) {
                FolderSize f;
                f.path = toUtf8(top->path());
                sumDirectory(top->path(), maxDepth, b, f, clampedTreeDepth, childCap);
                res.totalBytes += f.bytes;
                res.folders.push_back(std::move(f));
            } else if (fs::is_regular_file(st)) {
                const auto sz = top->file_size(e2);
                if (!e2) {
                    looseFiles.bytes += sz;
                    looseFiles.files += 1;
                    res.totalBytes += sz;
                }
            }
        }
        std::error_code e3;
        top.increment(e3);
        if (e3) break;
    }
    if (looseFiles.files > 0) res.folders.push_back(std::move(looseFiles));

    std::sort(res.folders.begin(), res.folders.end(),
              [](const FolderSize& a, const FolderSize& c) { return a.bytes > c.bytes; });
    if (topN > 0 && res.folders.size() > topN) res.folders.resize(topN);

    res.truncated = b.stop;
    res.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return res;
}
