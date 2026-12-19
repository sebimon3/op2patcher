#include "diagnostic_recorder.h"
#include "overlay_state.h"
#include <psapi.h>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <sstream>

namespace diagnostics {
namespace {

constexpr const char* names[] = {
    "end_scene_interval_us", "focused_render_window", "input_state", "heartbeat_age_ms",
    "reset_begin", "reset_hresult", "end_scene_failure_hresult", "load_step", "restore_save_us",
    "quick_restart_us", "reconstruct_us", "client_first_us", "client_second_us", "precache_done",
    "inventory_refresh_us", "catalog_chunk_us", "artifact_worker_us", "recipe_worker_us",
    "camera_mode", "game_foreground", "launcher_gap_us", "working_set_kib", "private_kib",
    "fov_centidegrees", "running_patches", "controller_flags"
};
static_assert(std::size(names) == Count);

std::string write_report(const Snapshot& snapshot) {
    const auto text = snapshot.csv();
    wchar_t root[32768]{};
    const auto n = GetEnvironmentVariableW(L"LOCALAPPDATA", root, _countof(root));
    if (!n || n >= _countof(root)) return {};
    auto dir = std::filesystem::path(root);
    if (!dir.is_absolute()) return {};
    for (auto part : {L"OP2Patcher", L"Diagnostics"}) {
        dir /= part;
        if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return {};
        const auto attr = GetFileAttributesW(dir.c_str());
        if (!(attr & FILE_ATTRIBUTE_DIRECTORY) || (attr & FILE_ATTRIBUTE_REPARSE_POINT)) return {};
    }
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char name[64]{};
    std::snprintf(name, sizeof(name), "report-%04u%02u%02u-%02u%02u%02u-%03u.csv",
        t.wYear,t.wMonth,t.wDay,t.wHour,t.wMinute,t.wSecond,t.wMilliseconds);
    const auto file = dir / name;
    const auto handle = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return {};
    DWORD written = 0;
    bool ok = WriteFile(handle, text.data(), DWORD(text.size()), &written, nullptr) &&
              written == text.size() && FlushFileBuffers(handle);
    if (!CloseHandle(handle)) ok = false;
    if (ok) return name;
    DeleteFileW(file.c_str());
    return {};
}

} // namespace

Snapshot::Snapshot(const Ring& ring, uint64_t until) : end(until) {
    const auto last = ring.next.load();
    const auto size = std::min(last, Ring::capacity);
    rows.reserve(size);
    bool expired = false;
    for (uint64_t i = 0; i < size; ++i) {
        Row row{};
        if (!ring.read(last - size + i + 1, row)) { ++gaps; continue; }
        if (row.time > end) continue;
        if (end - row.time > Ring::window) { expired = true; continue; }
        rows.push_back(row);
    }
    capped = last > size && !expired;
}

std::string Snapshot::csv() const {
    auto sorted = rows;
    std::stable_sort(sorted.begin(), sorted.end(), [](const Row& a, const Row& b) { return a.time < b.time; });
    std::vector<uint32_t> frames;
    unsigned longFrames = 0;
    for (auto& row : sorted) if (row.kind == Frame) {
        frames.push_back(row.value);
        if (row.value >= 50000) ++longFrames;
    }
    std::sort(frames.begin(), frames.end());
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << "age_us,metric,value\n0,format,1\n0,capacity_limited," << capped
        << "\n0,unreadable_slots," << gaps << "\n0,frame_count," << frames.size()
        << "\n0,frames_ge_50ms," << longFrames << '\n';
    if (!frames.empty()) for (auto p : {50,95,99,100})
        out << "0,interval_p" << p << "_us," << frames[(frames.size()*p-1)/100] << '\n';
    // Keep reports self-describing without serializing any user-provided strings.
    out << "0,input_legend_phase_low2_reader4_pda8_disabled16_keyboard32_mouse64_overflow128,1\n"
           "0,heartbeat_unknown_ms,4294967295\n"
           "0,loading_variables4_spawns5_objects6_slots8_queues9,1\n"
           "0,camera_eye0_chase1_freelook2,1\n"
           "0,patches_focus1_clip2_layout4_view8_bob16_air32_bhop64_hold128_decay256_loading512,1\n"
           "0,patches_wiki1024_notes2048_stashes4096_cursor8192_quickload16384_artifacts32768_items65536,1\n";
    for (const auto& row : sorted) out << end-row.time << ',' << names[row.kind] << ',' << row.value << '\n';
    return out.str();
}

void Recorder::clear() {
    if (ring_) UnmapViewOfFile(ring_);
    if (process_) CloseHandle(process_);
    ring_ = nullptr;
    process_ = nullptr;
    lastTick_ = sampled_ = stopped_ = 0;
    saved_ = false;
    matcher_.reset();
    message_.clear();
}

void Recorder::start(Ring* mapping, HANDLE child) {
    clear();
    ring_ = mapping;
    if (ring_) DuplicateHandle(GetCurrentProcess(), child, GetCurrentProcess(), &process_,
                               PROCESS_QUERY_INFORMATION | PROCESS_VM_READ, FALSE, 0);
}

void Recorder::tick(bool running, bool foreground, uint32_t features, uint32_t flags, float fov) {
    if (writing() && writer_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        std::string name;
        try { name = writer_.get(); } catch (...) {}
        saved_ = !name.empty();
        message_ = saved_ ? "Saved " + name : "Report export failed. Check free space and permissions.";
    }
    if (!ring_ || stopped_) return;
    const auto at = now();
    if (!running) {
        stopped_ = at;
        if (process_) CloseHandle(process_);
        process_ = nullptr;
        return;
    }
    const bool sample = !sampled_ || at - sampled_ >= 1'000'000;
    if (lastTick_ && at - lastTick_ >= 50'000) ring_->add(at, Service, at - lastTick_);
    lastTick_ = at;
    if (sample || foreground != foreground_) ring_->add(at, Foreground, foreground);
    foreground_ = foreground;
    if (sample) {
        sampled_ = at;
        PROCESS_MEMORY_COUNTERS_EX memory{};
        if (process_ && GetProcessMemoryInfo(process_, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof(memory))) {
            ring_->add(at, WorkingSet, memory.WorkingSetSize / 1024);
            ring_->add(at, PrivateBytes, memory.PrivateUsage / 1024);
        }
        ring_->add(at, Features, features);
        ring_->add(at, Controllers, flags);
        if ((flags & overlay::FovReady) && overlay::valid_fov(fov)) ring_->add(at, Fov, uint32_t(fov*100 + .5f));
    }
    if (!shortcut().keys.empty() && matcher_.poll(foreground, bindings_, foreground ? hotkeys::sample() : hotkeys::State{}) == 0)
        save();
}

void Recorder::save() {
    if (!ring_ || writing()) return;
    saved_ = false;
    try {
        Snapshot recent(*ring_, stopped_ ? stopped_ : now());
        if (recent.rows.empty()) { message_ = "No recent samples."; return; }
        writer_ = std::async(std::launch::async, write_report, std::move(recent));
    } catch (...) { message_ = "Could not start report export."; }
}

} // namespace diagnostics
