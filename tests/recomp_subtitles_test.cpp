#include "subtitles.h"
#include "subtitles_hook.h"
#include <array>
#include <cassert>
#include <cmath>
#include <string>
#include <vector>

int main() {
    using namespace openshao::subtitles;

    Clear();
    assert(!Loaded());
    assert(!CurrentLine(1000).has_value());

    // 1. Validate ADX duration parsing (44100 Hz, 88200 samples => 2000 ms).
    std::array<uint8_t, 16> adx{};
    adx[0] = 0x80; adx[1] = 0x00;
    adx[8] = 0x00; adx[9] = 0x00; adx[10] = 0xAC; adx[11] = 0x44; // 44100
    adx[12] = 0x00; adx[13] = 0x01; adx[14] = 0x58; adx[15] = 0x88; // 88200
    assert(AdxDurationMs(adx) == 2000);
    std::array<uint8_t, 16> bad_adx{};
    assert(AdxDurationMs(bad_adx) == 0);

    // 2. Parse a valid subtitle pack (single-line voice, multi-cue voice, and movie cues).
    const std::string sample = R"({
      "schema": 1,
      "voices": {
        "CS_VO_ARENA0011_01.ADX": {
          "speaker": "Raiden",
          "text": "Your efforts have not been in vain."
        },
        "cs_em_4_1.adx": {
          "cues": [
            { "start_ms": 500, "end_ms": 2500, "speaker": "Liu Kang", "text": "Line one." },
            { "start_ms": 3000, "end_ms": 5000, "speaker": "Kung Lao", "text": "Line two." }
          ]
        }
      },
      "movies": {
        "OPENING.SFD": [
          { "start_ms": 1000, "end_ms": 4000, "speaker": "Raiden", "text": "Earthrealm is safe." }
        ]
      }
    })";
    std::string error;
    assert(LoadJson(sample, error) && error.empty());
    assert(Loaded());

    // 3. Register voice extents and trigger via archive read.
    SetVoiceExtents(2, {
        {0x10000, 0x18000, "cs_vo_arena0011_01.adx", 3200},
        {0x20000, 0x60000, "cs_em_4_1.adx", 6000},
    });

    // Mid-file reads should not trigger a voice line.
    OnArchiveRead(2, 0x12000, 2048, 1000);
    assert(!CurrentLine(1000).has_value());

    // Start-of-stream read triggers the single-line voice using its ADX duration (3200 ms).
    OnArchiveRead(2, 0x10000, 2048, 1000);
    auto line = CurrentLine(1500);
    assert(line.has_value());
    assert(line->speaker == "Raiden");
    assert(line->text == "Your efforts have not been in vain.");
    assert(std::abs(line->alpha - 1.f) < 0.01f);

    // Fade-out in the final 250 ms and expiration after 3200 ms.
    auto fading = CurrentLine(4100);
    assert(fading.has_value() && fading->alpha > 0.f && fading->alpha < 1.f);
    assert(!CurrentLine(4200).has_value());

    // 4. Multi-cue voice line.
    OnArchiveRead(2, 0x20000, 2048, 10000);
    assert(!CurrentLine(10200).has_value());
    auto cue1 = CurrentLine(11000);
    assert(cue1.has_value() && cue1->speaker == "Liu Kang" && cue1->text == "Line one.");
    assert(!CurrentLine(12600).has_value());
    auto cue2 = CurrentLine(13500);
    assert(cue2.has_value() && cue2->speaker == "Kung Lao" && cue2->text == "Line two.");

    // 5. Movie playback takes priority and clears immediately on EndMovie (e.g. skipped).
    BeginMovie("/Device/CdRom0/FRONT/MOVIES/OPENING.SFD", 20000);
    assert(!CurrentLine(20500).has_value());
    auto movie_line = CurrentLine(22000);
    assert(movie_line.has_value() && movie_line->speaker == "Raiden" && movie_line->text == "Earthrealm is safe.");
    EndMovie();
    assert(!CurrentLine(22100).has_value());

    // 6. Reject invalid schema.
    assert(!LoadJson(R"({"schema": 99})", error) && !error.empty());

    Clear();
    assert(!Loaded());
    return 0;
}
