#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1.h>
#include <dwrite_2.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <WeaselIPCData.h>
#include <WeaselUI.h>
#include "../third_party/weasel/WeaselUI/HorizontalLayout.h"
#include "../bilingual_bridge/bilingual_layout.hpp"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

int g_failures = 0;

void Check(bool cond, const std::string& msg) {
  if (!cond) {
    ++g_failures;
    std::cerr << "[FAIL] " << msg << std::endl;
  }
}

std::wstring FormatLabel(const std::wstring& label, const wchar_t* fmt) {
  wchar_t buf[64]{};
  swprintf_s(buf, fmt, label.c_str());
  return buf;
}

weasel::UIStyle MakeTestStyle() {
  weasel::UIStyle s;
  s.layout_type = weasel::UIStyle::LAYOUT_HORIZONTAL;
  s.align_type = weasel::UIStyle::ALIGN_BOTTOM;
  s.inline_preedit = false;
  s.font_face = L"Microsoft YaHei UI";
  s.label_font_face = L"Microsoft YaHei UI";
  s.comment_font_face = L"Microsoft YaHei UI";
  s.font_point = 15;
  s.label_font_point = 15;
  s.comment_font_point = 13;
  s.label_text_format = L"%s. ";
  s.min_width = 160;
  s.min_height = 0;
  s.max_width = 0;
  s.border = 2;
  s.margin_x = 12;
  s.margin_y = 8;
  s.spacing = 10;
  s.candidate_spacing = 20;
  s.hilite_spacing = 4;
  s.hilite_padding_x = 4;
  s.hilite_padding_y = 4;
  s.round_corner = 6;
  s.round_corner_ex = 8;
  // Light Weasel-like theme (0xAABBGGRR).
  s.back_color = 0xFFFFFFFF;
  s.border_color = 0xFFD1D5DB;
  s.text_color = 0xFF1F2937;
  s.hilited_text_color = 0xFF111827;
  s.hilited_back_color = 0xFFE5E7EB;
  s.candidate_text_color = 0xFF111827;
  s.candidate_back_color = 0x00000000;
  s.label_text_color = 0xFF6B7280;
  s.comment_text_color = 0xFF6B7280;
  s.hilited_candidate_text_color = 0xFF111827;
  s.hilited_candidate_back_color = 0xFFE0ECFF;
  s.hilited_candidate_border_color = 0xFF93C5FD;
  s.hilited_label_text_color = 0xFF2563EB;
  s.hilited_comment_text_color = 0xFF4B5563;
  s.prevpage_color = 0xFF374151;
  s.nextpage_color = 0xFF374151;
  return s;
}

weasel::Context MakeContext(
    const std::wstring& preedit,
    const std::vector<std::wstring>& candidates,
    int highlighted = 0,
    int current_page = 0,
    bool is_last_page = false) {
  weasel::Context ctx;
  ctx.preedit.str = preedit;
  ctx.cinfo.highlighted = highlighted;
  ctx.cinfo.currentPage = current_page;
  ctx.cinfo.totalPages = 3;
  ctx.cinfo.is_last_page = is_last_page;
  for (size_t i = 0; i < candidates.size(); ++i) {
    weasel::Text lbl;
    lbl.str = std::to_wstring(i + 1);
    ctx.cinfo.labels.push_back(lbl);

    weasel::Text cand;
    cand.str = candidates[i];
    ctx.cinfo.candies.push_back(cand);

    weasel::Text cmt;
    ctx.cinfo.comments.push_back(cmt);
  }
  return ctx;
}

weasel::BilingualOverlayState MakeOverlay(
    const std::wstring& badge,
    const std::vector<std::wstring>& sub_texts) {
  weasel::BilingualOverlayState ov;
  ov.lang_badge = badge;
  ov.sub_texts = sub_texts;
  ov.max_sub_width_px = 160;
  ov.long_sentence_chars = 6;
  ov.long_sentence_sub_width_px = 320;
  ov.sub_font_scale = 0.75f;
  ov.sub_text_color_rgb = 0x6B7280;
  ov.sub_text_highlight_color_rgb = 0x374151;
  return ov;
}

struct RenderResult {
  CSize contentSize;
  CRect preeditRect;
  CRect prePageRect;
  CRect nextPageRect;
  CRect badgeRect;
  CRect highlightRect;
  std::vector<CRect> labelRects;
  std::vector<CRect> textRects;
  std::vector<CRect> candRects;
  std::vector<CRect> subRects;
  std::vector<int> subMaxWidths;
  bool hasSubTexts = false;
  uintmax_t pngBytes = 0;
  bool nonBlankPixels = false;
};

HRESULT SaveWicBitmapToPng(IWICImagingFactory* wic,
                           IWICBitmap* bmp,
                           const fs::path& out_path) {
  ComPtr<IWICStream> stream;
  HRESULT hr = wic->CreateStream(stream.GetAddressOf());
  if (FAILED(hr)) return hr;
  hr = stream->InitializeFromFilename(out_path.wstring().c_str(), GENERIC_WRITE);
  if (FAILED(hr)) return hr;

  ComPtr<IWICBitmapEncoder> encoder;
  hr = wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.GetAddressOf());
  if (FAILED(hr)) return hr;
  hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
  if (FAILED(hr)) return hr;

  ComPtr<IWICBitmapFrameEncode> frame;
  hr = encoder->CreateNewFrame(frame.GetAddressOf(), nullptr);
  if (FAILED(hr)) return hr;
  hr = frame->Initialize(nullptr);
  if (FAILED(hr)) return hr;

  UINT w = 0, h = 0;
  bmp->GetSize(&w, &h);
  frame->SetSize(w, h);
  WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppPBGRA;
  frame->SetPixelFormat(&fmt);
  hr = frame->WriteSource(bmp, nullptr);
  if (FAILED(hr)) return hr;
  hr = frame->Commit();
  if (FAILED(hr)) return hr;
  return encoder->Commit();
}

void DrawSingleText(ID2D1RenderTarget* rt,
                    IDWriteFactory2* dwrite,
                    IDWriteTextFormat1* fmt,
                    const CRect& rc,
                    const std::wstring& text,
                    uint32_t color_abgr,
                    ID2D1SolidColorBrush* brush) {
  if (!rt || !dwrite || !fmt || !brush || text.empty() ||
      rc.Width() <= 0 || rc.Height() <= 0) {
    return;
  }
  ComPtr<IDWriteTextLayout> layout;
  if (FAILED(dwrite->CreateTextLayout(
          text.c_str(), static_cast<UINT32>(text.size()), fmt,
          static_cast<float>(rc.Width()), static_cast<float>(rc.Height()),
          layout.GetAddressOf())) ||
      !layout) {
    return;
  }
  layout->SetReadingDirection(DWRITE_READING_DIRECTION_LEFT_TO_RIGHT);
  layout->SetFlowDirection(DWRITE_FLOW_DIRECTION_TOP_TO_BOTTOM);
  float ox = static_cast<float>(rc.left);
  float oy = static_cast<float>(rc.top);
  DWRITE_OVERHANG_METRICS omt{};
  if (SUCCEEDED(layout->GetOverhangMetrics(&omt)) && omt.left > 0) {
    ox += omt.left;
  }
  brush->SetColor(bime::WeaselColorToD2DColorF(color_abgr));
  rt->DrawTextLayout(D2D1::Point2F(ox, oy), layout.Get(), brush,
                     D2D1_DRAW_TEXT_OPTIONS_NONE);
}

RenderResult RenderScenario(const std::string& name,
                            float dpi,
                            const weasel::UIStyle& style_in,
                            const weasel::Context& ctx,
                            const weasel::BilingualOverlayState& overlay,
                            const fs::path& out_png,
                            IWICImagingFactory* wic,
                            ID2D1Factory* d2d_factory) {
  RenderResult res;
  weasel::UIStyle style = style_in;
  auto pD2D = std::make_shared<weasel::D2D>(style);
  pD2D->m_dpiX = dpi;
  pD2D->m_dpiY = dpi;
  pD2D->m_dpiScaleFontPoint = dpi / 72.0f;
  pD2D->m_dpiScaleLayout = dpi / 96.0f;
  pD2D->InitDirectWriteResources();
  Check(pD2D->m_pWriteFactory != nullptr, name + ": WriteFactory initialized");
  Check(pD2D->pTextFormat != nullptr, name + ": pTextFormat initialized");
  if (!pD2D->m_pWriteFactory || !pD2D->pTextFormat) {
    return res;
  }

  weasel::Status status;
  status.composing = true;
  weasel::HorizontalLayout layout(style, ctx, status, pD2D, overlay);
  layout.DoLayout();

  res.contentSize = layout.GetContentSize();
  res.preeditRect = layout.GetPreeditRect();
  res.prePageRect = layout.GetPrepageRect();
  res.nextPageRect = layout.GetNextpageRect();
  res.badgeRect = layout.GetBilingualBadgeRect();
  res.highlightRect = layout.GetHighlightRect();
  res.hasSubTexts = layout.HasBilingualSubTexts();

  const int n = static_cast<int>(ctx.cinfo.candies.size());
  for (int i = 0; i < n; ++i) {
    res.labelRects.push_back(layout.GetCandidateLabelRect(i));
    res.textRects.push_back(layout.GetCandidateTextRect(i));
    res.candRects.push_back(layout.GetCandidateRect(i));
    res.subRects.push_back(layout.GetCandidateSubTextRect(i));
    res.subMaxWidths.push_back(layout.GetCandidateSubTextMaxWidth(i));
  }

  const UINT img_w = static_cast<UINT>((std::max)(16, static_cast<int>(res.contentSize.cx)));
  const UINT img_h = static_cast<UINT>((std::max)(16, static_cast<int>(res.contentSize.cy)));

  ComPtr<IWICBitmap> wic_bmp;
  HRESULT hr = wic->CreateBitmap(img_w, img_h, GUID_WICPixelFormat32bppPBGRA,
                                 WICBitmapCacheOnLoad, wic_bmp.GetAddressOf());
  Check(SUCCEEDED(hr) && wic_bmp, name + ": CreateBitmap");
  if (FAILED(hr) || !wic_bmp) return res;

  // Keep 96 DPI on the WIC RT because Layout + D2D fonts are already DPI-scaled in pixels.
  D2D1_RENDER_TARGET_PROPERTIES rt_props = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_SOFTWARE,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
      96.0f, 96.0f);
  ComPtr<ID2D1RenderTarget> rt;
  hr = d2d_factory->CreateWicBitmapRenderTarget(wic_bmp.Get(), rt_props, rt.GetAddressOf());
  Check(SUCCEEDED(hr) && rt, name + ": CreateWicBitmapRenderTarget");
  if (FAILED(hr) || !rt) return res;

  ComPtr<ID2D1SolidColorBrush> brush;
  hr = rt->CreateSolidColorBrush(D2D1::ColorF(D2D1::ColorF::Black), brush.GetAddressOf());
  Check(SUCCEEDED(hr) && brush, name + ": CreateSolidColorBrush");

  ComPtr<IDWriteTextFormat1> subFormat;
  ComPtr<IDWriteInlineObject> ellipsisSign;
  hr = bime::CreateSubTextFormat(
      pD2D->m_pWriteFactory.Get(), style.font_face, style.font_point,
      pD2D->m_dpiScaleFontPoint, overlay.sub_font_scale,
      subFormat.GetAddressOf(), ellipsisSign.GetAddressOf());
  Check(SUCCEEDED(hr) && subFormat, name + ": CreateSubTextFormat");

  rt->BeginDraw();
  rt->Clear(bime::WeaselColorToD2DColorF(style.back_color));

  // Panel border.
  const CRect& contentRc = layout.GetContentRect();
  const float r_ex = static_cast<float>(style.round_corner_ex) * pD2D->m_dpiScaleLayout;
  const float border_w = static_cast<float>(style.border) * pD2D->m_dpiScaleLayout;
  D2D1_ROUNDED_RECT bg_rr{
      D2D1::RectF(static_cast<float>(contentRc.left) + border_w * 0.5f,
                  static_cast<float>(contentRc.top) + border_w * 0.5f,
                  static_cast<float>(contentRc.right) - border_w * 0.5f,
                  static_cast<float>(contentRc.bottom) - border_w * 0.5f),
      r_ex, r_ex};
  brush->SetColor(bime::WeaselColorToD2DColorF(style.back_color));
  rt->FillRoundedRectangle(bg_rr, brush.Get());
  brush->SetColor(bime::WeaselColorToD2DColorF(style.border_color));
  rt->DrawRoundedRectangle(bg_rr, brush.Get(), (std::max)(1.0f, border_w));

  // Preedit & page indicators (Row 0).
  if (!ctx.preedit.str.empty() && !res.preeditRect.IsRectNull()) {
    DrawSingleText(rt.Get(), pD2D->m_pWriteFactory.Get(),
                   pD2D->pPreeditFormat.Get(), res.preeditRect,
                   ctx.preedit.str, style.text_color, brush.Get());
    DrawSingleText(rt.Get(), pD2D->m_pWriteFactory.Get(),
                   pD2D->pPreeditFormat.Get(), res.prePageRect,
                   L"<",
                   ctx.cinfo.currentPage ? style.prevpage_color : style.text_color,
                   brush.Get());
    DrawSingleText(rt.Get(), pD2D->m_pWriteFactory.Get(),
                   pD2D->pPreeditFormat.Get(), res.nextPageRect,
                   L">",
                   ctx.cinfo.is_last_page ? style.text_color : style.nextpage_color,
                   brush.Get());
  }

  // Row 0 Badge.
  if (!overlay.lang_badge.empty() && !res.badgeRect.IsRectNull()) {
    const uint32_t badgeCol = bime::ResolveBadgeWeaselColor(
        overlay.sub_text_color_rgb, style.back_color);
    bime::DrawLanguageBadge(rt.Get(), pD2D->m_pWriteFactory.Get(),
                            subFormat.Get(), overlay.lang_badge,
                            res.badgeRect, badgeCol, brush.Get());
  }

  // Candidate backgrounds & Row 1 text.
  const float r_cand = static_cast<float>(style.round_corner) * pD2D->m_dpiScaleLayout;
  const int padx = static_cast<int>(style.hilite_padding_x * pD2D->m_dpiScaleLayout);
  const int pady = static_cast<int>(style.hilite_padding_y * pD2D->m_dpiScaleLayout);
  std::vector<std::wstring> candStrings;
  std::vector<RECT> drawSubRects;
  for (int i = 0; i < n; ++i) {
    const bool hilited = (i == ctx.cinfo.highlighted);
    if (hilited) {
      CRect hrc = res.candRects[i];
      hrc.InflateRect(padx, pady);
      D2D1_ROUNDED_RECT hrr{
          D2D1::RectF(static_cast<float>(hrc.left), static_cast<float>(hrc.top),
                      static_cast<float>(hrc.right), static_cast<float>(hrc.bottom)),
          r_cand, r_cand};
      brush->SetColor(bime::WeaselColorToD2DColorF(style.hilited_candidate_back_color));
      rt->FillRoundedRectangle(hrr, brush.Get());
      brush->SetColor(bime::WeaselColorToD2DColorF(style.hilited_candidate_border_color));
      rt->DrawRoundedRectangle(hrr, brush.Get(), 1.0f);
    }

    const std::wstring lbl = FormatLabel(ctx.cinfo.labels[i].str, style.label_text_format.c_str());
    DrawSingleText(rt.Get(), pD2D->m_pWriteFactory.Get(), pD2D->pLabelFormat.Get(),
                   res.labelRects[i], lbl,
                   hilited ? style.hilited_label_text_color : style.label_text_color,
                   brush.Get());
    DrawSingleText(rt.Get(), pD2D->m_pWriteFactory.Get(), pD2D->pTextFormat.Get(),
                   res.textRects[i], ctx.cinfo.candies[i].str,
                   hilited ? style.hilited_candidate_text_color : style.candidate_text_color,
                   brush.Get());
    candStrings.push_back(ctx.cinfo.candies[i].str);
    drawSubRects.push_back(res.subRects[i]);
  }

  // Row 2 Sub-texts.
  if (res.hasSubTexts && !overlay.sub_texts.empty()) {
    bime::BilingualUIState bimeState;
    bimeState.sub_texts = overlay.sub_texts;
    bimeState.lang_badge = overlay.lang_badge;
    bimeState.config.max_sub_width_px = overlay.max_sub_width_px;
    bimeState.config.long_sentence_chars = overlay.long_sentence_chars;
    bimeState.config.long_sentence_sub_width_px = overlay.long_sentence_sub_width_px;
    bimeState.config.sub_font_scale = overlay.sub_font_scale;
    bimeState.config.sub_text_color_rgb = overlay.sub_text_color_rgb;
    bimeState.config.sub_text_highlight_color_rgb = overlay.sub_text_highlight_color_rgb;

    bime::DrawSubTexts(rt.Get(), pD2D->m_pWriteFactory.Get(), subFormat.Get(),
                       ellipsisSign.Get(), bimeState, candStrings, drawSubRects,
                       res.subMaxWidths, ctx.cinfo.highlighted,
                       style.back_color, style.hilited_candidate_back_color,
                       brush.Get());
  }

  hr = rt->EndDraw();
  Check(SUCCEEDED(hr), name + ": EndDraw");

  // Verify non-blank pixel variation (not solid background).
  ComPtr<IWICBitmapLock> lock;
  WICRect lock_rect{0, 0, static_cast<INT>(img_w), static_cast<INT>(img_h)};
  if (SUCCEEDED(wic_bmp->Lock(&lock_rect, WICBitmapLockRead, lock.GetAddressOf())) && lock) {
    UINT buf_sz = 0;
    UINT stride = 0;
    BYTE* ptr = nullptr;
    if (SUCCEEDED(lock->GetStride(&stride)) &&
        SUCCEEDED(lock->GetDataPointer(&buf_sz, &ptr)) && ptr && buf_sz >= 4) {
      const uint32_t first_px = *reinterpret_cast<const uint32_t*>(ptr);
      for (UINT y = 0; y < img_h && !res.nonBlankPixels; ++y) {
        const uint32_t* row = reinterpret_cast<const uint32_t*>(ptr + y * stride);
        for (UINT x = 0; x < img_w; ++x) {
          if (row[x] != first_px) {
            res.nonBlankPixels = true;
            break;
          }
        }
      }
    }
  }
  Check(res.nonBlankPixels, name + ": rendered pixels have non-blank content");

  hr = SaveWicBitmapToPng(wic, wic_bmp.Get(), out_png);
  Check(SUCCEEDED(hr), name + ": SaveWicBitmapToPng -> " + out_png.string());
  if (fs::exists(out_png)) {
    res.pngBytes = fs::file_size(out_png);
  }
  Check(res.pngBytes > 1024, name + ": PNG size > 1KB (" + std::to_string(res.pngBytes) + ")");

  std::cout << "[RENDER] " << name << " dpi=" << dpi
            << " size=" << res.contentSize.cx << "x" << res.contentSize.cy
            << " png_bytes=" << res.pngBytes << std::endl;
  return res;
}

void AssertBilingualGeometry(const std::string& name,
                            const RenderResult& r,
                            size_t count) {
  Check(r.candRects.size() >= count && r.subRects.size() >= count,
        name + ": rect vector sizes match candidate count");
  if (r.candRects.size() < count || r.subRects.size() < count) {
    return;
  }
  Check(r.hasSubTexts, name + ": hasSubTexts == true");
  Check(r.badgeRect.Width() > 0 && r.badgeRect.Height() > 0,
        name + ": badgeRect non-empty");
  if (!r.preeditRect.IsRectNull()) {
    Check(r.preeditRect.right < r.badgeRect.left,
          name + ": preedit.right (" + std::to_string(r.preeditRect.right) +
              ") < badge.left (" + std::to_string(r.badgeRect.left) + ")");
  }
  if (!r.prePageRect.IsRectNull()) {
    Check(r.badgeRect.right < r.prePageRect.left,
          name + ": badge.right (" + std::to_string(r.badgeRect.right) +
              ") < prePage.left (" + std::to_string(r.prePageRect.left) + ")");
  }
  Check(r.badgeRect.bottom <= r.candRects[0].top,
        name + ": badge.bottom <= cand0.top");
  for (size_t i = 0; i < count; ++i) {
    Check(!r.subRects[i].IsRectNull(),
          name + ": subRect[" + std::to_string(i) + "] non-empty");
    Check(r.subRects[i].left == r.textRects[i].left,
          name + ": sub[" + std::to_string(i) + "].left (" +
              std::to_string(r.subRects[i].left) + ") == text.left (" +
              std::to_string(r.textRects[i].left) + ")");
    Check(r.subRects[i].left > r.labelRects[i].left,
          name + ": sub[" + std::to_string(i) + "].left > label.left");
    Check(r.subRects[i].top > r.textRects[i].bottom,
          name + ": sub[" + std::to_string(i) + "].top > text.bottom");
    Check(r.candRects[i].bottom >= r.subRects[i].bottom,
          name + ": candRect[" + std::to_string(i) + "].bottom >= sub.bottom");
    Check(r.candRects[i].right >= r.subRects[i].right,
          name + ": candRect[" + std::to_string(i) + "].right >= sub.right");
    if (i + 1 < count) {
      Check(r.candRects[i].right < r.candRects[i + 1].left,
            name + ": candRect[" + std::to_string(i) + "].right (" +
                std::to_string(r.candRects[i].right) + ") < candRect[" +
                std::to_string(i + 1) + "].left (" +
                std::to_string(r.candRects[i + 1].left) + ")");
      Check(r.subRects[i].right < r.textRects[i + 1].left,
            name + ": subRect[" + std::to_string(i) + "].right < next text.left");
    }
  }
  Check(r.highlightRect.EqualRect(&r.candRects[0]) == TRUE,
        name + ": highlightRect matches candRect[0] (encloses Row 1 + Row 2)");
}

}  // namespace

int main() {
  HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  Check(SUCCEEDED(hr), "CoInitializeEx");

  {
    ComPtr<IWICImagingFactory> wic;
    hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                          IID_PPV_ARGS(wic.GetAddressOf()));
    Check(SUCCEEDED(hr) && wic, "Create IWICImagingFactory");

    ComPtr<ID2D1Factory> d2d_factory;
    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,
                           d2d_factory.GetAddressOf());
    Check(SUCCEEDED(hr) && d2d_factory, "Create ID2D1Factory");

    const fs::path out_dir = R"(D:\bilingual-ime\.cache\phase3_renders)";
    fs::create_directories(out_dir);

    const weasel::UIStyle style = MakeTestStyle();

    // 1. UI::SetBilingualUIState triggers refresh when dirty.
    {
      weasel::UI ui;
      auto ov = MakeOverlay(L"[EN]", {L"apple"});
      ui.SetBilingualUIState(ov);
      Check(ui.bilingualState().lang_badge == L"[EN]", "UI::SetBilingualUIState stored badge");
    }

    // 2. Contrast check on dark background & dark highlight bar.
    {
      const uint32_t dark_bg = 0xFF1E1E1E;   // dark gray (0xAABBGGRR)
      const uint32_t dark_hi = 0xFF2563EB;   // blue highlight (dark lum)
      const uint32_t col_norm = bime::ResolveSubTextWeaselColor(0x6B7280, dark_bg, false);
      const uint32_t col_hi = bime::ResolveSubTextWeaselColor(0x374151, dark_hi, true);
      Check(bime::RelativeLuminanceWeaselColor(col_norm) > 0.30f,
            "Dark theme normal sub-text contrast brightened");
      Check(bime::RelativeLuminanceWeaselColor(col_hi) > 0.65f,
            "Dark highlight sub-text contrast brightened");
    }

    // 3. EN 100%, 150%, 200% DPI renders.
    const auto en_ctx = MakeContext(
        L"ping guo", {L"苹果", L"水果", L"笔记本电脑", L"吃火锅"});
    const auto en_ov = MakeOverlay(
        L"[EN]", {L"apple", L"fruit", L"laptop computer", L"eat hotpot"});
    const auto r_en_100 = RenderScenario("en_100", 96.0f, style, en_ctx, en_ov,
                                         out_dir / "en_100.png", wic.Get(), d2d_factory.Get());
    const auto r_en_150 = RenderScenario("en_150", 144.0f, style, en_ctx, en_ov,
                                         out_dir / "en_150.png", wic.Get(), d2d_factory.Get());
    const auto r_en_200 = RenderScenario("en_200", 192.0f, style, en_ctx, en_ov,
                                         out_dir / "en_200.png", wic.Get(), d2d_factory.Get());

    AssertBilingualGeometry("en_100", r_en_100, 4);
    AssertBilingualGeometry("en_150", r_en_150, 4);
    AssertBilingualGeometry("en_200", r_en_200, 4);

    Check(r_en_200.contentSize.cx > r_en_150.contentSize.cx &&
              r_en_150.contentSize.cx > r_en_100.contentSize.cx,
          "Monotonic content width across 100% -> 150% -> 200% DPI");
    Check(r_en_200.contentSize.cy > r_en_150.contentSize.cy &&
              r_en_150.contentSize.cy > r_en_100.contentSize.cy,
          "Monotonic content height across 100% -> 150% -> 200% DPI");

    // 4. JA 150% (Yu Gothic UI fallback)
    const auto ja_ctx = MakeContext(L"ping guo", {L"苹果", L"吃饭", L"笔记本"});
    const auto ja_ov = MakeOverlay(L"[JA]", {L"りんご", L"食べる", L"ノートPC"});
    const auto r_ja_150 = RenderScenario("ja_150", 144.0f, style, ja_ctx, ja_ov,
                                         out_dir / "ja_150.png", wic.Get(), d2d_factory.Get());
    AssertBilingualGeometry("ja_150", r_ja_150, 3);

    // 5. KO 150% (Malgun Gothic fallback)
    const auto ko_ctx = MakeContext(L"ping guo", {L"苹果", L"吃饭", L"笔记本"});
    const auto ko_ov = MakeOverlay(L"[KO]", {L"사과", L"먹다", L"노트북"});
    const auto r_ko_150 = RenderScenario("ko_150", 144.0f, style, ko_ctx, ko_ov,
                                         out_dir / "ko_150.png", wic.Get(), d2d_factory.Get());
    AssertBilingualGeometry("ko_150", r_ko_150, 3);

    // 6. FR 150% (Segoe UI accented Latin)
    const auto fr_ctx = MakeContext(L"ka fei", {L"咖啡", L"苹果", L"简历"});
    const auto fr_ov = MakeOverlay(L"[FR]", {L"café crème", L"pomme", L"résumé"});
    const auto r_fr_150 = RenderScenario("fr_150", 144.0f, style, fr_ctx, fr_ov,
                                         out_dir / "fr_150.png", wic.Get(), d2d_factory.Get());
    AssertBilingualGeometry("fr_150", r_fr_150, 3);

    // 7. Long sentence clamp + ellipsis at 150% DPI (cand 0 >= 6 chars -> 320*1.5=480px; cand 1 -> 160*1.5=240px).
    const auto long_ctx = MakeContext(
        L"wo xiang qu chi huo guo",
        {L"我想去吃火锅底料和牛肉", L"吃火锅", L"去吃饭"});
    const auto long_ov = MakeOverlay(
        L"[EN]",
        {L"I really want to go eat spicy Sichuan hotpot with beef slices and fresh vegetables tonight",
         L"extremely long restaurant hotpot translation overflowing one sixty px clamp",
         L"go eat a meal"});
    const auto r_long_150 = RenderScenario(
        "long_ellipsis_150", 144.0f, style, long_ctx, long_ov,
        out_dir / "long_ellipsis_150.png", wic.Get(), d2d_factory.Get());
    AssertBilingualGeometry("long_ellipsis_150", r_long_150, 3);
    Check(r_long_150.subRects[0].Width() > 240 && r_long_150.subRects[0].Width() <= 480,
          "Candidate 0 long sentence width clamped to 480px at 150% DPI (got " +
              std::to_string(r_long_150.subRects[0].Width()) + ")");
    Check(r_long_150.subRects[1].Width() <= 240 && r_long_150.subRects[1].Width() >= 200,
          "Candidate 1 width clamped to 240px at 150% DPI (got " +
              std::to_string(r_long_150.subRects[1].Width()) + ")");

    // 8. OFF mode single-row collapse at 150% DPI.
    const auto off_ov = MakeOverlay(L"", {});
    const auto r_off_150 = RenderScenario(
        "off_collapse_150", 144.0f, style, en_ctx, off_ov,
        out_dir / "off_collapse_150.png", wic.Get(), d2d_factory.Get());
    Check(!r_off_150.hasSubTexts, "off_collapse_150: hasSubTexts == false");
    Check(r_off_150.badgeRect.IsRectNull() == TRUE, "off_collapse_150: badgeRect empty");
    for (size_t i = 0; i < r_off_150.subRects.size(); ++i) {
      Check(r_off_150.subRects[i].IsRectNull() == TRUE,
            "off_collapse_150: subRect[" + std::to_string(i) + "] empty");
    }
    Check(r_off_150.contentSize.cy < r_en_150.contentSize.cy,
          "off_collapse_150 collapses strictly smaller (" +
              std::to_string(r_off_150.contentSize.cy) + " < " +
              std::to_string(r_en_150.contentSize.cy) + ")");

    weasel::DeviceResources::Get().Reset();
  }

  CoUninitialize();
  if (g_failures > 0) {
    std::cerr << "PHASE 3 UI RENDER TEST FAILED: " << g_failures << " assertion(s) failed."
              << std::endl;
    return 1;
  }
  std::cout << "ALL PHASE 3 UI RENDER TESTS PASSED (8 scenarios rendered to D:\\bilingual-ime\\.cache\\phase3_renders)."
            << std::endl;
  return 0;
}
