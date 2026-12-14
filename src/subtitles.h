#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace openshao::subtitles {

struct Cue {
    int64_t start_ms = 0;
    int64_t end_ms = 0;
    std::string speaker;
    std::string text;
};

struct ActiveLine {
    std::string speaker;
    std::string text;
    float alpha = 1.f;
};

struct VoiceExtent {
    uint64_t start = 0;
    uint64_t end = 0;
    std::string name;
    int64_t duration_ms = 0;
};

using ArchiveRead = std::function<bool(std::string_view name, uint64_t at, std::span<uint8_t> bytes)>;
using ArchiveSize = std::function<uint64_t(std::string_view name)>;

// Parse a subtitles.json payload into the active runtime catalog.
bool LoadJson(std::string_view json_text, std::string& error);
bool LoadFile(const std::filesystem::path& path, std::string& error);
void Clear();
bool Loaded();

// Compute ADX duration in milliseconds from a 16-byte header, or 0 if invalid.
int64_t AdxDurationMs(std::span<const uint8_t> header);

// Index the 23 English/shared AFS voice banks across GAMEDATA.WAD..WAK so stream reads map back to filenames.
size_t IndexArchives(const ArchiveRead& read, const ArchiveSize& size);
void SetVoiceExtents(unsigned volume, std::vector<VoiceExtent> extents);

// Runtime playback notifications.
void OnArchiveRead(unsigned volume, uint64_t offset, size_t size, int64_t now_ms = -1);
void TriggerVoice(std::string_view filename, int64_t duration_ms = 0, int64_t now_ms = -1);
void BeginMovie(std::string_view path_or_stem, int64_t now_ms = -1);
void EndMovie();

// Query the subtitle line visible at now_ms (uses steady_clock when now_ms < 0).
std::optional<ActiveLine> CurrentLine(int64_t now_ms = -1);

}
