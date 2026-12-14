#include "subtitle_overlay.h"
#include "subtitles.h"
#include "launcher.h"
#include <algorithm>
#include <cmath>
#include <imgui.h>

namespace openshao::subtitles {

void DrawOverlay() {
    if (!Loaded() || !launcher::Current().subtitles) return;
    const auto line = CurrentLine();
    if (!line || line->text.empty() || line->alpha <= 0.f) return;

    const auto* viewport = ImGui::GetMainViewport();
    if (!viewport || viewport->Size.x <= 0.f || viewport->Size.y <= 0.f) return;

    ImDrawList* draw = ImGui::GetForegroundDrawList();
    ImFont* font = ImGui::GetFont();
    if (!draw || !font) return;

    const float font_size = std::clamp(viewport->Size.y * 0.032f, 18.f, 44.f);
    const float speaker_size = font_size * 0.86f;
    const float max_width = std::min(viewport->Size.x * 0.74f, 1120.f);
    const float pad_x = font_size * 0.65f;
    const float pad_y = font_size * 0.42f;
    const float speaker_gap = line->speaker.empty() ? 0.f : font_size * 0.18f;

    const ImVec2 body_size = font->CalcTextSizeA(font_size, FLT_MAX, max_width, line->text.c_str());
    const ImVec2 speaker_dim = line->speaker.empty()
        ? ImVec2{0.f, 0.f}
        : font->CalcTextSizeA(speaker_size, FLT_MAX, max_width, line->speaker.c_str());

    const float content_w = std::max(body_size.x, speaker_dim.x);
    const float content_h = body_size.y + (line->speaker.empty() ? 0.f : speaker_dim.y + speaker_gap);
    const float box_w = content_w + pad_x * 2.f;
    const float box_h = content_h + pad_y * 2.f;

    const float center_x = viewport->WorkPos.x + viewport->WorkSize.x * 0.5f;
    const float bottom_margin = viewport->WorkSize.y * 0.06f;
    const float box_x = std::floor(center_x - box_w * 0.5f);
    const float box_y = std::floor(viewport->WorkPos.y + viewport->WorkSize.y - bottom_margin - box_h);

    const float a = std::clamp(line->alpha, 0.f, 1.f);
    const ImU32 bg_col = IM_COL32(8, 8, 12, int(190.f * a));
    const ImU32 border_col = IM_COL32(255, 255, 255, int(28.f * a));
    const ImU32 shadow_col = IM_COL32(0, 0, 0, int(220.f * a));
    const ImU32 speaker_col = IM_COL32(242, 198, 92, int(255.f * a));
    const ImU32 text_col = IM_COL32(246, 246, 246, int(255.f * a));

    const float rounding = font_size * 0.28f;
    draw->AddRectFilled({box_x, box_y}, {box_x + box_w, box_y + box_h}, bg_col, rounding);
    draw->AddRect({box_x, box_y}, {box_x + box_w, box_y + box_h}, border_col, rounding);

    float cursor_y = box_y + pad_y;
    const float shadow_off = std::max(1.f, font_size * 0.055f);

    if (!line->speaker.empty()) {
        const float sx = std::floor(center_x - speaker_dim.x * 0.5f);
        draw->AddText(font, speaker_size, {sx + shadow_off, cursor_y + shadow_off}, shadow_col,
                      line->speaker.c_str(), nullptr, max_width);
        draw->AddText(font, speaker_size, {sx, cursor_y}, speaker_col,
                      line->speaker.c_str(), nullptr, max_width);
        cursor_y += speaker_dim.y + speaker_gap;
    }

    const float tx = std::floor(center_x - body_size.x * 0.5f);
    draw->AddText(font, font_size, {tx + shadow_off, cursor_y + shadow_off}, shadow_col,
                  line->text.c_str(), nullptr, max_width);
    draw->AddText(font, font_size, {tx, cursor_y}, text_col,
                  line->text.c_str(), nullptr, max_width);
}

}
