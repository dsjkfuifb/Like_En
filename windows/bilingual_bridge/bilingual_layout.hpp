#pragma once

#include <windows.h>
#include <d2d1.h>
#include <dwrite_2.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>
#include <vector>

#include "bilingual_bridge.hpp"

namespace bime {

struct SubTextMetrics {
    int width = 0;
    int height = 0;
    int max_width_px = 0;
    bool has_text = false;
};

// Color conversion & contrast helpers.
// Note: bilingual.yaml uses 0xRRGGBB, while Weasel UIStyle / D2D::SetBrushColor uses 0xAABBGGRR.
D2D1_COLOR_F RgbToD2DColorF(uint32_t rgb, float alpha = 1.0f);
D2D1_COLOR_F WeaselColorToD2DColorF(uint32_t abgr);
uint32_t RgbToWeaselColor(uint32_t rgb, uint8_t alpha = 0xFF);
float RelativeLuminanceRgb(uint32_t rgb);
float RelativeLuminanceWeaselColor(uint32_t abgr);
uint32_t ResolveSubTextWeaselColor(uint32_t configured_rgb,
                                     uint32_t background_abgr,
                                     bool is_highlighted);
uint32_t ResolveBadgeWeaselColor(uint32_t configured_rgb,
                                   uint32_t panel_back_abgr);

// Counts Unicode codepoints in UTF-16 (treats surrogate pairs as 1 codepoint).
size_t CountUtf16CodePoints(const std::wstring& text);

// Creates a DirectWrite text format scaled by sub_font_scale with multi-script
// fallback (Segoe UI -> Microsoft YaHei UI -> Yu Gothic UI -> Malgun Gothic)
// and an ellipsis trimming sign.
HRESULT CreateSubTextFormat(IDWriteFactory2* dwrite_factory,
                            const std::wstring& primary_font_face,
                            int main_font_point,
                            float dpi_scale_font_point,
                            float sub_font_scale,
                            IDWriteTextFormat1** out_format,
                            IDWriteInlineObject** out_ellipsis_sign);

// Measures one candidate's sub-text clamped to max_sub_width_px (or
// long_sentence_sub_width_px for candidate 0 when >= long_sentence_chars).
SubTextMetrics MeasureSubText(IDWriteFactory2* dwrite_factory,
                              IDWriteTextFormat1* sub_format,
                              IDWriteInlineObject* ellipsis_sign,
                              const std::wstring& candidate,
                              const std::wstring& sub_text,
                              size_t candidate_index,
                              const BilingualUIConfig& config,
                              float dpi_scale_layout);

SIZE MeasureLanguageBadge(IDWriteFactory2* dwrite_factory,
                          IDWriteTextFormat1* badge_format,
                          const std::wstring& badge_text);

int ComputeSubLineGap(float dpi_scale_layout);

// Computes top-right badge rectangle on Row 0 without overlapping preedit,
// page buttons, or status icon.
RECT ComputeBadgeRect(int content_width,
                      int real_margin_x,
                      int row0_top,
                      int row0_bottom,
                      int prepage_left,
                      int status_icon_left,
                      bool has_page_buttons,
                      bool has_status_icon,
                      SIZE badge_size,
                      int badge_gap);

// Draws all non-empty sub-texts at sub_rects[i] with ellipsis trimming and
// contrast-aware colors. Never wraps translations in parentheses.
void DrawSubTexts(ID2D1RenderTarget* rt,
                  IDWriteFactory2* dwrite_factory,
                  IDWriteTextFormat1* sub_format,
                  IDWriteInlineObject* ellipsis_sign,
                  const BilingualUIState& ui_state,
                  const std::vector<std::wstring>& candidates,
                  const std::vector<RECT>& sub_rects,
                  const std::vector<int>& sub_limit_widths,
                  int highlighted_index,
                  uint32_t normal_back_abgr,
                  uint32_t hilited_back_abgr,
                  ID2D1SolidColorBrush* brush);

void DrawLanguageBadge(ID2D1RenderTarget* rt,
                       IDWriteFactory2* dwrite_factory,
                       IDWriteTextFormat1* badge_format,
                       const std::wstring& badge_text,
                       const RECT& badge_rect,
                       uint32_t weasel_color_abgr,
                       ID2D1SolidColorBrush* brush);

}  // namespace bime
