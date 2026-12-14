#include "subtitles.h"
#include "subtitles_hook.h"
#include "mods/json.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

namespace openshao::subtitles {
namespace {

constexpr int64_t kDefaultVoiceDurationMs = 3000;
constexpr int64_t kMinimumVoiceDurationMs = 1500;
constexpr int64_t kFadeOutMs = 250;
constexpr int64_t kVoiceDebounceMs = 800;
constexpr uint64_t kStreamStartWindow = 4096;
constexpr uint64_t kPwfAlignment = 0x800;

constexpr std::array<const char*, 8> kVolumes{
    "GAMEDATA.WAD", "GAMEDATA.WAE", "GAMEDATA.WAF", "GAMEDATA.WAG",
    "GAMEDATA.WAH", "GAMEDATA.WAI", "GAMEDATA.WAJ", "GAMEDATA.WAK"};

constexpr std::array<uint32_t, 23> kVoiceBankRecords{
    7027, 7041, 7042, 7043, 7048, 7080, 7081, 7108, 7109, 7132, 7133,
    7154, 7155, 7175, 7176, 7187, 7213, 7214, 7232, 7233, 7244, 7271, 7272};

struct VoiceEntry {
    std::vector<Cue> cues;
    int64_t duration_ms = 0; // Explicit override when cues has a single un-timed line.
};

struct State {
    std::mutex mutex;
    std::map<std::string, VoiceEntry> voices;
    std::map<std::string, std::vector<Cue>> movies;
    std::array<std::vector<VoiceExtent>, 8> extents{};

    std::string active_movie;
    int64_t movie_start_ms = 0;

    std::string active_voice;
    int64_t voice_start_ms = 0;
    int64_t voice_duration_ms = 0;
};

State g_state;
std::atomic<bool> g_has_subtitles{false};

int64_t NowMs(int64_t override_ms) {
    if (override_ms >= 0) return override_ms;
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

std::string Lower(std::string_view value) {
    std::string out(value);
    for (char& c : out) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return out;
}

std::string MovieStem(std::string_view input) {
    std::string s = Lower(input);
    std::replace(s.begin(), s.end(), '\\', '/');
    const auto slash = s.find_last_of('/');
    if (slash != std::string::npos) s.erase(0, slash + 1);
    const auto dot = s.find_last_of('.');
    if (dot != std::string::npos) s.erase(dot);
    return s;
}

uint32_t ReadLe32(std::span<const uint8_t> data, size_t at) {
    return uint32_t(data[at]) | (uint32_t(data[at + 1]) << 8) |
           (uint32_t(data[at + 2]) << 16) | (uint32_t(data[at + 3]) << 24);
}

uint32_t ReadBe32(std::span<const uint8_t> data, size_t at) {
    return (uint32_t(data[at]) << 24) | (uint32_t(data[at + 1]) << 16) |
           (uint32_t(data[at + 2]) << 8) | uint32_t(data[at + 3]);
}

Cue ParseCue(const mods::Json& item) {
    Cue cue;
    cue.start_ms = item.At("start_ms").Number();
    cue.end_ms = item.At("end_ms").Number();
    if (cue.start_ms < 0 || cue.end_ms <= cue.start_ms)
        throw std::runtime_error("Subtitle cue must have 0 <= start_ms < end_ms");
    if (item.Has("speaker")) cue.speaker = item.At("speaker").Text();
    cue.text = item.At("text").Text();
    return cue;
}

std::optional<ActiveLine> ResolveCue(const std::vector<Cue>& cues, int64_t elapsed_ms, int64_t fallback_end_ms) {
    if (elapsed_ms < 0) return std::nullopt;
    for (const auto& cue : cues) {
        const int64_t end_ms = cue.end_ms > 0 ? cue.end_ms : fallback_end_ms;
        if (end_ms <= cue.start_ms) continue;
        if (elapsed_ms >= cue.start_ms && elapsed_ms < end_ms) {
            if (cue.text.empty()) return std::nullopt;
            const int64_t remaining = end_ms - elapsed_ms;
            float alpha = 1.f;
            if (remaining < kFadeOutMs) alpha = std::clamp(float(remaining) / float(kFadeOutMs), 0.f, 1.f);
            return ActiveLine{cue.speaker, cue.text, alpha};
        }
    }
    return std::nullopt;
}

}

int64_t AdxDurationMs(std::span<const uint8_t> header) {
    if (header.size() < 16 || header[0] != 0x80 || header[1] != 0x00) return 0;
    const uint32_t sample_rate = ReadBe32(header, 8);
    const uint32_t total_samples = ReadBe32(header, 12);
    if (sample_rate == 0 || total_samples == 0) return 0;
    return int64_t((uint64_t(total_samples) * 1000ULL) / uint64_t(sample_rate));
}

bool LoadJson(std::string_view json_text, std::string& error) {
    error.clear();
    try {
        const auto root = mods::Json::Parse(json_text);
        if (root.Has("schema") && root.At("schema").Number() != 1)
            throw std::runtime_error("Unsupported subtitle schema version");

        std::map<std::string, VoiceEntry> parsed_voices;
        if (root.Has("voices")) {
            const auto& obj = std::get<mods::Json::Object>(root.At("voices").value);
            for (const auto& [raw_key, val] : obj) {
                const std::string key = Lower(raw_key);
                VoiceEntry entry;
                if (val.Has("cues")) {
                    for (const auto& item : val.At("cues").Items()) entry.cues.push_back(ParseCue(item));
                    std::sort(entry.cues.begin(), entry.cues.end(),
                              [](const Cue& a, const Cue& b) { return a.start_ms < b.start_ms; });
                } else {
                    Cue cue;
                    cue.start_ms = 0;
                    cue.end_ms = val.Has("duration_ms") ? val.At("duration_ms").Number() : 0;
                    if (val.Has("speaker")) cue.speaker = val.At("speaker").Text();
                    cue.text = val.At("text").Text();
                    entry.duration_ms = cue.end_ms;
                    entry.cues.push_back(std::move(cue));
                }
                if (!entry.cues.empty()) parsed_voices.emplace(key, std::move(entry));
            }
        }

        std::map<std::string, std::vector<Cue>> parsed_movies;
        if (root.Has("movies")) {
            const auto& obj = std::get<mods::Json::Object>(root.At("movies").value);
            for (const auto& [raw_key, val] : obj) {
                const std::string key = MovieStem(raw_key);
                std::vector<Cue> cues;
                for (const auto& item : val.Items()) cues.push_back(ParseCue(item));
                std::sort(cues.begin(), cues.end(),
                          [](const Cue& a, const Cue& b) { return a.start_ms < b.start_ms; });
                if (!cues.empty()) parsed_movies.emplace(key, std::move(cues));
            }
        }

        std::lock_guard lock(g_state.mutex);
        g_state.voices = std::move(parsed_voices);
        g_state.movies = std::move(parsed_movies);
        g_state.active_movie.clear();
        g_state.active_voice.clear();
        const bool loaded = !g_state.voices.empty() || !g_state.movies.empty();
        g_has_subtitles.store(loaded, std::memory_order_release);
        if (loaded) {
            g_begin_movie_hook.store([](std::string_view name) { BeginMovie(name); }, std::memory_order_release);
            g_end_movie_hook.store([]() { EndMovie(); }, std::memory_order_release);
        } else {
            g_begin_movie_hook.store(nullptr, std::memory_order_release);
            g_end_movie_hook.store(nullptr, std::memory_order_release);
        }
        return true;
    } catch (const std::exception& e) {
        error = e.what();
        return false;
    }
}

bool LoadFile(const std::filesystem::path& path, std::string& error) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        error = "Cannot open subtitle file: " + path.string();
        return false;
    }
    std::ostringstream buffer;
    buffer << input.rdbuf();
    return LoadJson(buffer.str(), error);
}

void Clear() {
    std::lock_guard lock(g_state.mutex);
    g_state.voices.clear();
    g_state.movies.clear();
    for (auto& v : g_state.extents) v.clear();
    g_state.active_movie.clear();
    g_state.active_voice.clear();
    g_has_subtitles.store(false, std::memory_order_release);
    g_archive_read_hook.store(nullptr, std::memory_order_release);
    g_begin_movie_hook.store(nullptr, std::memory_order_release);
    g_end_movie_hook.store(nullptr, std::memory_order_release);
}

bool Loaded() {
    return g_has_subtitles.load(std::memory_order_acquire);
}

void SetVoiceExtents(unsigned volume, std::vector<VoiceExtent> extents) {
    if (volume >= 8) return;
    std::sort(extents.begin(), extents.end(),
              [](const VoiceExtent& a, const VoiceExtent& b) { return a.start < b.start; });
    std::lock_guard lock(g_state.mutex);
    g_state.extents[volume] = std::move(extents);
}

size_t IndexArchives(const ArchiveRead& read, const ArchiveSize& size) {
    if (!read || !size) return 0;
    std::array<uint64_t, 8> vol_sizes{};
    for (size_t i = 0; i < kVolumes.size(); ++i) vol_sizes[i] = size(kVolumes[i]);
    if (vol_sizes[0] < 32) return 0;

    std::array<uint8_t, 32> header{};
    if (!read(kVolumes[0], 0, header)) return 0;
    if (std::string_view(reinterpret_cast<const char*>(header.data()), 4) != "PWF ") return 0;

    const uint32_t count = ReadLe32(header, 12);
    const uint64_t stride = ReadLe32(header, 16);
    if (count == 0 || count > 65536 || stride < kPwfAlignment || (stride % kPwfAlignment) != 0) return 0;
    if (32 + uint64_t(count) * 8 > vol_sizes[0]) return 0;

    std::vector<uint8_t> table(size_t(count) * 8);
    if (!read(kVolumes[0], 32, table)) return 0;

    auto read_global = [&](uint64_t global_offset, std::span<uint8_t> out) -> bool {
        const uint64_t vol = global_offset / stride;
        const uint64_t pos = global_offset % stride;
        if (vol >= kVolumes.size() || pos > vol_sizes[vol] || out.size() > vol_sizes[vol] - pos) return false;
        return out.empty() || read(kVolumes[vol], pos, out);
    };

    std::array<std::vector<VoiceExtent>, 8> indexed{};
    size_t total = 0;

    for (const uint32_t rec_index : kVoiceBankRecords) {
        if (rec_index >= count) continue;
        const uint32_t a = ReadLe32(table, size_t(rec_index) * 8);
        const uint32_t b = ReadLe32(table, size_t(rec_index) * 8 + 4);
        if (b & 0x80000000U) continue; // Voice banks are uncompressed AFS records.
        const uint64_t rec_offset = a;
        const uint64_t rec_size = b;
        if (rec_size < 16) continue;

        std::array<uint8_t, 8> prefix{};
        if (!read_global(rec_offset, prefix)) continue;
        if (std::string_view(reinterpret_cast<const char*>(prefix.data()), 4) != std::string_view("AFS\0", 4)) continue;

        const uint32_t member_count = ReadLe32(prefix, 4);
        const uint64_t afs_table_bytes = 16 + uint64_t(member_count) * 8;
        if (member_count == 0 || member_count > 32768 || afs_table_bytes > rec_size) continue;

        std::vector<uint8_t> afs_table(static_cast<size_t>(afs_table_bytes));
        if (!read_global(rec_offset, afs_table)) continue;

        const uint64_t names_at = ReadLe32(afs_table, 8 + size_t(member_count) * 8);
        const uint64_t names_size = ReadLe32(afs_table, 12 + size_t(member_count) * 8);
        if (names_at > rec_size || names_size > rec_size - names_at ||
            names_size < uint64_t(member_count) * 48 || names_size > 16 * 1024 * 1024) continue;

        std::vector<uint8_t> names(static_cast<size_t>(names_size));
        if (!read_global(rec_offset + names_at, names)) continue;

        for (uint32_t i = 0; i < member_count; ++i) {
            const uint64_t at = ReadLe32(afs_table, 8 + size_t(i) * 8);
            const uint64_t bytes = ReadLe32(afs_table, 12 + size_t(i) * 8);
            if (bytes < 16 || at > rec_size || bytes > rec_size - at) continue;

            const auto begin = names.begin() + size_t(i) * 48;
            const auto end = std::find(begin, begin + 32, uint8_t(0));
            std::string name = Lower(std::string_view(reinterpret_cast<const char*>(&*begin), size_t(end - begin)));
            if (name.empty()) continue;

            const uint64_t member_global = rec_offset + at;
            const uint64_t vol = member_global / stride;
            const uint64_t vol_pos = member_global % stride;
            if (vol >= kVolumes.size()) continue;

            std::array<uint8_t, 16> adx_hdr{};
            int64_t duration_ms = 0;
            if (read_global(member_global, adx_hdr)) duration_ms = AdxDurationMs(adx_hdr);

            indexed[vol].push_back({vol_pos, vol_pos + bytes, std::move(name), duration_ms});
            ++total;
        }
    }

    for (unsigned v = 0; v < 8; ++v) SetVoiceExtents(v, std::move(indexed[v]));
    if (total > 0) {
        g_archive_read_hook.store([](unsigned vol, uint64_t off, size_t sz) {
            OnArchiveRead(vol, off, sz);
        }, std::memory_order_release);
    }
    return total;
}

void OnArchiveRead(unsigned volume, uint64_t offset, size_t size, int64_t now_ms) {
    if (!g_has_subtitles.load(std::memory_order_acquire) || volume >= 8 || size == 0) return;

    std::lock_guard lock(g_state.mutex);
    if (g_state.voices.empty()) return;
    const auto& list = g_state.extents[volume];
    if (list.empty()) return;

    // Find the last extent with start <= offset.
    auto it = std::upper_bound(list.begin(), list.end(), offset,
                               [](uint64_t off, const VoiceExtent& e) { return off < e.start; });
    if (it == list.begin()) return;
    --it;
    if (offset >= it->end) return;
    if (offset - it->start >= kStreamStartWindow) return;

    const auto voice_it = g_state.voices.find(it->name);
    if (voice_it == g_state.voices.end()) return;

    const int64_t t = NowMs(now_ms);
    if (g_state.active_voice == it->name && (t - g_state.voice_start_ms) < kVoiceDebounceMs) return;

    g_state.active_voice = it->name;
    g_state.voice_start_ms = t;
    g_state.voice_duration_ms = it->duration_ms > 0 ? it->duration_ms : kDefaultVoiceDurationMs;
}

void TriggerVoice(std::string_view filename, int64_t duration_ms, int64_t now_ms) {
    if (!g_has_subtitles.load(std::memory_order_acquire)) return;
    const std::string key = Lower(filename);
    std::lock_guard lock(g_state.mutex);
    if (g_state.voices.find(key) == g_state.voices.end()) return;
    const int64_t t = NowMs(now_ms);
    g_state.active_voice = key;
    g_state.voice_start_ms = t;
    g_state.voice_duration_ms = duration_ms > 0 ? duration_ms : kDefaultVoiceDurationMs;
}

void BeginMovie(std::string_view path_or_stem, int64_t now_ms) {
    std::lock_guard lock(g_state.mutex);
    g_state.active_voice.clear();
    g_state.active_movie = MovieStem(path_or_stem);
    g_state.movie_start_ms = NowMs(now_ms);
}

void EndMovie() {
    std::lock_guard lock(g_state.mutex);
    g_state.active_movie.clear();
}

std::optional<ActiveLine> CurrentLine(int64_t now_ms) {
    if (!g_has_subtitles.load(std::memory_order_acquire)) return std::nullopt;
    const int64_t t = NowMs(now_ms);

    std::lock_guard lock(g_state.mutex);
    if (!g_state.active_movie.empty()) {
        const auto it = g_state.movies.find(g_state.active_movie);
        if (it != g_state.movies.end()) {
            return ResolveCue(it->second, t - g_state.movie_start_ms, 0);
        }
        return std::nullopt;
    }

    if (!g_state.active_voice.empty()) {
        const auto it = g_state.voices.find(g_state.active_voice);
        if (it == g_state.voices.end()) return std::nullopt;
        const int64_t fallback_end = std::max(
            kMinimumVoiceDurationMs,
            it->second.duration_ms > 0 ? it->second.duration_ms : g_state.voice_duration_ms);
        return ResolveCue(it->second.cues, t - g_state.voice_start_ms, fallback_end);
    }

    return std::nullopt;
}

}
