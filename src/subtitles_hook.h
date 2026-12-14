#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace openshao::subtitles {

using ArchiveReadCallback = void (*)(unsigned volume, uint64_t offset, size_t size);
using BeginMovieCallback = void (*)(std::string_view path_or_stem);
using EndMovieCallback = void (*)();

inline std::atomic<ArchiveReadCallback> g_archive_read_hook{nullptr};
inline std::atomic<BeginMovieCallback> g_begin_movie_hook{nullptr};
inline std::atomic<EndMovieCallback> g_end_movie_hook{nullptr};

inline void NotifyArchiveRead(unsigned volume, uint64_t offset, size_t size) {
    if (const auto cb = g_archive_read_hook.load(std::memory_order_acquire)) cb(volume, offset, size);
}

inline void NotifyBeginMovie(std::string_view path_or_stem) {
    if (const auto cb = g_begin_movie_hook.load(std::memory_order_acquire)) cb(path_or_stem);
}

inline void NotifyEndMovie() {
    if (const auto cb = g_end_movie_hook.load(std::memory_order_acquire)) cb();
}

}
