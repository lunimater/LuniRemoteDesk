#include "ui_kit.h"

#include <imgui_internal.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <unordered_map>

#include "fonts_embedded.h"

namespace ui {

Palette P;
bool gLight = false;
float gScale = 1.f;
ImFont *fBody, *fMedium, *fSmall, *fH2, *fTitle, *fIconXL;

static ImVec4 Hex(unsigned rgb, float a = 1.f) {
  return ImVec4(((rgb >> 16) & 255) / 255.f, ((rgb >> 8) & 255) / 255.f, (rgb & 255) / 255.f, a);
}
ImU32 Col(const ImVec4& c, float alpha) { return ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, c.w * alpha)); }
ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t) {
  return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

// ------------------------------------------------------------------ fonts

static ImFont* AddFont(const unsigned char* data, size_t size, float px) {
  ImGuiIO& io = ImGui::GetIO();
  ImFontConfig cfg;
  cfg.FontDataOwnedByAtlas = false;  // static arrays
  cfg.OversampleH = 2;
  cfg.OversampleV = 2;
  cfg.PixelSnapH = false;
  ImFont* f = io.Fonts->AddFontFromMemoryTTF((void*)data, (int)size, px, &cfg, io.Fonts->GetGlyphRangesDefault());
  static const ImWchar extra[] = {0x2010, 0x2027, 0x2190, 0x2199, 0x25CB, 0x25CF, 0x2713, 0x2713, 0};
  ImFontConfig merge;
  merge.MergeMode = true;
  merge.FontDataOwnedByAtlas = false;
  io.Fonts->AddFontFromMemoryTTF((void*)data, (int)size, px, &merge, extra);
  static const ImWchar icons[] = {ICON_MIN_LUCIDE, ICON_MAX_LUCIDE, 0};
  ImFontConfig ic;
  ic.MergeMode = true;
  ic.FontDataOwnedByAtlas = false;
  ic.GlyphMinAdvanceX = px * 1.1f;
  ic.GlyphOffset = ImVec2(0, px * 0.12f);  // Lucide sits a touch high next to Inter
  io.Fonts->AddFontFromMemoryTTF((void*)kLucide, (int)kLucideSize, px * 1.05f, &ic, icons);
  return f;
}

void LoadFonts(float scale) {
  gScale = scale;
  ImGuiIO& io = ImGui::GetIO();
  io.Fonts->Clear();
  fBody = AddFont(kInterRegular, kInterRegularSize, 15.f * scale);
  fMedium = AddFont(kInterSemiBold, kInterSemiBoldSize, 15.f * scale);
  fSmall = AddFont(kInterRegular, kInterRegularSize, 13.f * scale);
  fH2 = AddFont(kInterSemiBold, kInterSemiBoldSize, 18.f * scale);
  fTitle = AddFont(kInterBold, kInterBoldSize, 26.f * scale);
  fIconXL = AddFont(kInterSemiBold, kInterSemiBoldSize, 24.f * scale);
  io.FontDefault = fBody;
}

// ------------------------------------------------------------------ theme

void ApplyTheme(bool light, float scale) {
  gLight = light;
  gScale = scale;
  if (light) {
    P.bg = Hex(0xF4F5F8);
    P.sidebar = Hex(0xECEEF3);
    P.surface = Hex(0xFFFFFF);
    P.surface2 = Hex(0xF0F2F6);
    P.border = Hex(0xE1E4EB);
    P.text = Hex(0x161A22);
    P.muted = Hex(0x5F6878);
    P.accent = Hex(0x4C6BFF);
    P.good = Hex(0x13A066);
    P.bad = Hex(0xD7373F);
    P.warn = Hex(0xC07E07);
  } else {
    P.bg = Hex(0x0E1015);
    P.sidebar = Hex(0x111319);
    P.surface = Hex(0x171A21);
    P.surface2 = Hex(0x20242D);
    P.border = Hex(0x2A2F3A);
    P.text = Hex(0xE8EAF0);
    P.muted = Hex(0x8E97A8);
    P.accent = Hex(0x7089FF);
    P.good = Hex(0x3DD68C);
    P.bad = Hex(0xF2555A);
    P.warn = Hex(0xF5B748);
  }
  P.accentSoft = ImVec4(P.accent.x, P.accent.y, P.accent.z, light ? 0.12f : 0.18f);
  P.onAccent = Hex(0xFFFFFF);

  ImGuiStyle& s = ImGui::GetStyle();
  s = ImGuiStyle();
  s.WindowPadding = ImVec2(28, 24);
  s.FramePadding = ImVec2(12, 8);
  s.ItemSpacing = ImVec2(10, 10);
  s.ItemInnerSpacing = ImVec2(8, 6);
  s.CellPadding = ImVec2(0, 12);
  s.WindowRounding = 0;
  s.ChildRounding = 14;
  s.FrameRounding = 8;
  s.PopupRounding = 10;
  s.GrabRounding = 8;
  s.ScrollbarRounding = 8;
  s.TabRounding = 8;
  s.ScrollbarSize = 10;
  s.WindowBorderSize = 0;
  s.ChildBorderSize = 1;
  s.PopupBorderSize = 1;
  s.FrameBorderSize = light ? 1.f : 0.f;
  s.SelectableTextAlign = ImVec2(0, 0.5f);

  ImVec4* c = s.Colors;
  for (int i = 0; i < ImGuiCol_COUNT; ++i) c[i] = P.text;
  c[ImGuiCol_Text] = P.text;
  c[ImGuiCol_TextDisabled] = P.muted;
  c[ImGuiCol_WindowBg] = P.bg;
  c[ImGuiCol_ChildBg] = P.surface;
  c[ImGuiCol_PopupBg] = P.surface;
  c[ImGuiCol_Border] = P.border;
  c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_FrameBg] = P.surface2;
  c[ImGuiCol_FrameBgHovered] = Mix(P.surface2, P.accent, 0.08f);
  c[ImGuiCol_FrameBgActive] = Mix(P.surface2, P.accent, 0.14f);
  c[ImGuiCol_TitleBg] = P.surface;
  c[ImGuiCol_TitleBgActive] = P.surface;
  c[ImGuiCol_TitleBgCollapsed] = P.surface;
  c[ImGuiCol_MenuBarBg] = P.surface;
  c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ScrollbarGrab] = P.border;
  c[ImGuiCol_ScrollbarGrabHovered] = Mix(P.border, P.muted, 0.4f);
  c[ImGuiCol_ScrollbarGrabActive] = P.muted;
  c[ImGuiCol_CheckMark] = P.accent;
  c[ImGuiCol_SliderGrab] = P.accent;
  c[ImGuiCol_SliderGrabActive] = P.accent;
  c[ImGuiCol_Button] = P.surface2;
  c[ImGuiCol_ButtonHovered] = Mix(P.surface2, P.text, 0.07f);
  c[ImGuiCol_ButtonActive] = Mix(P.surface2, P.text, 0.12f);
  c[ImGuiCol_Header] = P.accentSoft;
  c[ImGuiCol_HeaderHovered] = Mix(P.surface2, P.accent, 0.12f);
  c[ImGuiCol_HeaderActive] = Mix(P.surface2, P.accent, 0.2f);
  c[ImGuiCol_Separator] = P.border;
  c[ImGuiCol_SeparatorHovered] = P.border;
  c[ImGuiCol_SeparatorActive] = P.accent;
  c[ImGuiCol_ResizeGrip] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ResizeGripHovered] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_ResizeGripActive] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_Tab] = P.surface2;
  c[ImGuiCol_TabHovered] = P.surface;
  c[ImGuiCol_TabSelected] = P.surface;
  c[ImGuiCol_TabSelectedOverline] = P.accent;
  c[ImGuiCol_TableHeaderBg] = P.surface;
  c[ImGuiCol_TableBorderStrong] = P.border;
  c[ImGuiCol_TableBorderLight] = P.border;
  c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
  c[ImGuiCol_TableRowBgAlt] = ImVec4(P.surface2.x, P.surface2.y, P.surface2.z, 0.5f);
  c[ImGuiCol_TextSelectedBg] = P.accentSoft;
  c[ImGuiCol_NavHighlight] = P.accent;
  c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, light ? 0.25f : 0.55f);
  c[ImGuiCol_PlotLines] = P.accent;
  c[ImGuiCol_PlotHistogram] = P.accent;
  s.ScaleAllSizes(scale);
}

// ------------------------------------------------------------------ text

void TextMuted(const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  ImGui::PushStyleColor(ImGuiCol_Text, P.muted);
  ImGui::TextV(fmt, ap);
  ImGui::PopStyleColor();
  va_end(ap);
}

void TextColored(const ImVec4& c, const char* fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  ImGui::PushStyleColor(ImGuiCol_Text, c);
  ImGui::TextV(fmt, ap);
  ImGui::PopStyleColor();
  va_end(ap);
}

void Wrapped(const char* text, const ImVec4& color) {
  ImGui::PushStyleColor(ImGuiCol_Text, color);
  ImGui::PushTextWrapPos(0.f);
  ImGui::TextUnformatted(text);
  ImGui::PopTextWrapPos();
  ImGui::PopStyleColor();
}

ImVec4 ToneColor(Tone t) {
  switch (t) {
    case Tone::Good: return P.good;
    case Tone::Warn: return P.warn;
    case Tone::Bad: return P.bad;
    default: return P.accent;
  }
}

// ------------------------------------------------------------------ nav

bool NavItem(const char* icon, const char* label, bool selected, bool dot) {
  ImGuiWindow* w = ImGui::GetCurrentWindow();
  ImGui::PushID(label);
  const float h = S(40);
  ImVec2 pos = ImGui::GetCursorScreenPos();
  ImVec2 size(ImGui::GetContentRegionAvail().x, h);
  bool clicked = ImGui::InvisibleButton("##nav", size);
  bool hovered = ImGui::IsItemHovered();
  ImDrawList* dl = w->DrawList;
  if (selected)
    dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + h), Col(P.accentSoft), S(10));
  else if (hovered)
    dl->AddRectFilled(pos, ImVec2(pos.x + size.x, pos.y + h), Col(P.text, 0.05f), S(10));
  if (selected) dl->AddRectFilled(ImVec2(pos.x, pos.y + S(10)), ImVec2(pos.x + S(3), pos.y + h - S(10)), Col(P.accent), S(2));
  ImVec4 fg = selected ? P.accent : (hovered ? P.text : Mix(P.muted, P.text, 0.35f));
  ImFont* f = selected ? fMedium : fBody;
  float ty = pos.y + (h - f->FontSize) * 0.5f;
  dl->AddText(f, f->FontSize, ImVec2(pos.x + S(14), ty), Col(fg), icon);
  dl->AddText(f, f->FontSize, ImVec2(pos.x + S(44), ty), Col(selected ? P.text : fg), label);
  if (dot) dl->AddCircleFilled(ImVec2(pos.x + size.x - S(16), pos.y + h * 0.5f), S(4), Col(P.accent));
  ImGui::PopID();
  return clicked;
}

// ------------------------------------------------------------------ page

void PageHeader(const char* icon, const char* title, const char* subtitle) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  const float tile = S(48);
  dl->AddRectFilled(p, ImVec2(p.x + tile, p.y + tile), Col(P.accentSoft), S(14));
  ImVec2 isz = fIconXL->CalcTextSizeA(fIconXL->FontSize, FLT_MAX, 0, icon);
  dl->AddText(fIconXL, fIconXL->FontSize, ImVec2(p.x + (tile - isz.x) * 0.5f, p.y + (tile - fIconXL->FontSize) * 0.5f - S(2)),
              Col(P.accent), icon);
  ImGui::SetCursorScreenPos(ImVec2(p.x + tile + S(16), p.y - S(2)));
  ImGui::PushFont(fTitle);
  ImGui::TextUnformatted(title);
  ImGui::PopFont();
  ImGui::SetCursorScreenPos(ImVec2(p.x + tile + S(16), p.y + S(30)));
  ImGui::PushFont(fBody);
  TextMuted("%s", subtitle);
  ImGui::PopFont();
  ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + tile + S(22)));
}

bool Segmented(const char* id, const std::vector<std::string>& items, int& current, const std::vector<bool>& dots) {
  ImGui::PushID(id);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImFont* f = fMedium;
  const float padX = S(16), h = S(36), inset = S(4);
  float total = inset * 2;
  std::vector<float> widths;
  for (auto& it : items) {
    float w = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, it.c_str()).x + padX * 2;
    widths.push_back(w);
    total += w;
  }
  ImVec2 p = ImGui::GetCursorScreenPos();
  dl->AddRectFilled(p, ImVec2(p.x + total, p.y + h), Col(P.surface2), S(10));
  if (gLight) dl->AddRect(p, ImVec2(p.x + total, p.y + h), Col(P.border), S(10));
  bool changed = false;
  float x = p.x + inset;
  for (size_t i = 0; i < items.size(); ++i) {
    ImVec2 a(x, p.y + inset), b(x + widths[i], p.y + h - inset);
    ImGui::SetCursorScreenPos(a);
    ImGui::PushID((int)i);
    if (ImGui::InvisibleButton("##seg", ImVec2(widths[i], h - inset * 2)) && current != (int)i) {
      current = (int)i;
      changed = true;
    }
    bool hov = ImGui::IsItemHovered();
    ImGui::PopID();
    bool sel = current == (int)i;
    if (sel) {
      dl->AddRectFilled(a, b, Col(gLight ? P.surface : Mix(P.surface2, P.text, 0.10f)), S(8));
      if (gLight) dl->AddRect(a, b, Col(P.border), S(8));
    }
    ImVec4 fg = sel ? P.text : (hov ? P.text : P.muted);
    dl->AddText(f, f->FontSize, ImVec2(a.x + padX, a.y + (b.y - a.y - f->FontSize) * 0.5f), Col(fg), items[i].c_str());
    if (i < dots.size() && dots[i]) dl->AddCircleFilled(ImVec2(b.x - S(7), a.y + S(7)), S(3.5f), Col(P.accent));
    x += widths[i];
  }
  ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + S(18)));
  ImGui::PopID();
  return changed;
}

void BeginCard(const char* id, const char* icon, const char* title, const char* subtitle) {
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(S(22), S(18)));
  ImGui::PushStyleColor(ImGuiCol_Border, P.border);
  ImGui::BeginChild(id, ImVec2(0, 0),
                    ImGuiChildFlags_Borders | ImGuiChildFlags_AutoResizeY | ImGuiChildFlags_AlwaysUseWindowPadding,
                    ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
  if (title) {
    if (icon) {
      ImGui::PushFont(fH2);
      TextColored(P.accent, "%s", icon);
      ImGui::SameLine();
      ImGui::TextUnformatted(title);
      ImGui::PopFont();
    } else {
      ImGui::PushFont(fH2);
      ImGui::TextUnformatted(title);
      ImGui::PopFont();
    }
    if (subtitle) {
      ImGui::PushFont(fSmall);
      Wrapped(subtitle, P.muted);
      ImGui::PopFont();
    }
    ImGui::Dummy(ImVec2(0, S(2)));
  }
}

void EndCard() {
  ImGui::EndChild();
  ImGui::PopStyleColor();
  ImGui::PopStyleVar();
  ImGui::Dummy(ImVec2(0, S(8)));
}

// Width of the control column. Inside a Row's control this is that row's column width
// (asking again there would otherwise take 42% of the column itself, far too narrow).
static float gRowControlWidth = 0;
float ControlWidth() {
  if (gRowControlWidth > 0) return gRowControlWidth;
  return std::min(S(320), ImGui::GetContentRegionAvail().x * 0.42f);
}

// Rows are laid out by hand (not a table) so dividers span the whole card and
// the control column lines up on the right.
static bool gFirstRow = true;

void BeginRows(const char* id) {
  gFirstRow = true;
  ImGui::PushID(id);
}

void Row(const char* title, const char* desc, const std::function<void()>& control, const char* note) {
  const float x0 = ImGui::GetCursorPosX();
  const float avail = ImGui::GetContentRegionAvail().x;
  const float cw = ControlWidth();
  if (!gFirstRow) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddRectFilled(ImVec2(p.x, p.y + S(4)), ImVec2(p.x + avail, p.y + S(4) + 1), Col(P.border));
    ImGui::Dummy(ImVec2(0, S(14)));
  } else {
    ImGui::Dummy(ImVec2(0, S(2)));
  }
  gFirstRow = false;
  const float top = ImGui::GetCursorPosY();

  ImGui::BeginGroup();
  ImGui::PushTextWrapPos(x0 + avail - cw - S(32));
  ImGui::PushFont(fMedium);
  ImGui::TextUnformatted(title);
  ImGui::PopFont();
  if (desc && *desc) {
    ImGui::PushFont(fSmall);
    ImGui::PushStyleColor(ImGuiCol_Text, P.muted);
    ImGui::TextUnformatted(desc);
    ImGui::PopStyleColor();
    ImGui::PopFont();
  }
  ImGui::PopTextWrapPos();
  ImGui::EndGroup();
  const float textBottom = ImGui::GetCursorPosY();

  ImGui::SetCursorPos(ImVec2(x0 + avail - cw, top + S(2)));
  ImGui::PushID(title);
  ImGui::BeginGroup();
  ImGui::SetNextItemWidth(cw);
  gRowControlWidth = cw;
  control();
  gRowControlWidth = 0;
  if (note) {
    ImGui::PushFont(fSmall);
    ImGui::PushTextWrapPos(x0 + avail);
    ImGui::PushStyleColor(ImGuiCol_Text, P.muted);
    ImGui::TextUnformatted(note);
    ImGui::PopStyleColor();
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
  }
  ImGui::EndGroup();
  ImGui::PopID();
  const float ctrlBottom = ImGui::GetCursorPosY();
  ImGui::SetCursorPos(ImVec2(x0, std::max(textBottom, ctrlBottom)));
  ImGui::Dummy(ImVec2(0, S(2)));
}

void EndRows() { ImGui::PopID(); }

// ------------------------------------------------------------------ controls

bool Button(const char* label, Btn kind, ImVec2 size) {
  ImVec4 bg, hov, act, fg;
  switch (kind) {
    case Btn::Primary:
      bg = P.accent; hov = Mix(P.accent, P.onAccent, 0.12f); act = Mix(P.accent, ImVec4(0, 0, 0, 1), 0.12f); fg = P.onAccent;
      break;
    case Btn::Danger:
      bg = ImVec4(P.bad.x, P.bad.y, P.bad.z, 0.14f); hov = ImVec4(P.bad.x, P.bad.y, P.bad.z, 0.22f);
      act = ImVec4(P.bad.x, P.bad.y, P.bad.z, 0.3f); fg = P.bad;
      break;
    case Btn::Ghost:
      bg = ImVec4(0, 0, 0, 0); hov = ImVec4(P.text.x, P.text.y, P.text.z, 0.06f);
      act = ImVec4(P.text.x, P.text.y, P.text.z, 0.1f); fg = P.text;
      break;
    default:
      bg = P.surface2; hov = Mix(P.surface2, P.text, 0.07f); act = Mix(P.surface2, P.text, 0.12f); fg = P.text;
  }
  ImGui::PushStyleColor(ImGuiCol_Button, bg);
  ImGui::PushStyleColor(ImGuiCol_ButtonHovered, hov);
  ImGui::PushStyleColor(ImGuiCol_ButtonActive, act);
  ImGui::PushStyleColor(ImGuiCol_Text, fg);
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(16), S(9)));
  ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, kind == Btn::Secondary && gLight ? 1.f : 0.f);
  ImGui::PushFont(fMedium);
  bool r = ImGui::Button(label, size);
  ImGui::PopFont();
  ImGui::PopStyleVar(2);
  ImGui::PopStyleColor(4);
  return r;
}

bool IconButton(const char* icon, const char* tooltip, Btn kind) {
  ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(S(10), S(9)));
  bool r = Button(icon, kind);
  ImGui::PopStyleVar();
  if (tooltip && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", tooltip);
  return r;
}

bool Toggle(const char* id, bool* v) {
  ImGuiStorage* st = ImGui::GetStateStorage();
  const float w = S(44), h = S(24);
  // Right-align within the available width (settings rows).
  float avail = ImGui::GetContentRegionAvail().x;
  if (avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - w);
  ImVec2 p = ImGui::GetCursorScreenPos();
  ImGui::PushID(id);
  bool clicked = ImGui::InvisibleButton("##toggle", ImVec2(w, h));
  ImGuiID key = ImGui::GetItemID();
  ImGui::PopID();
  if (clicked) *v = !*v;
  float t = st->GetFloat(key, *v ? 1.f : 0.f);
  float target = *v ? 1.f : 0.f;
  t += (target - t) * std::min(1.f, ImGui::GetIO().DeltaTime * 18.f);
  if (std::abs(target - t) < 0.01f) t = target;
  st->SetFloat(key, t);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec4 off = gLight ? Hex(0xD3D7E0) : Hex(0x343A47);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), Col(Mix(off, P.accent, t)), h * 0.5f);
  float r = h * 0.5f - S(3);
  ImVec2 c(p.x + h * 0.5f + t * (w - h), p.y + h * 0.5f);
  dl->AddCircleFilled(ImVec2(c.x, c.y + S(1)), r, IM_COL32(0, 0, 0, 40));
  dl->AddCircleFilled(c, r, IM_COL32(255, 255, 255, 255));
  if (ImGui::IsItemHovered()) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
  return clicked;
}

void Dot(const ImVec4& c) {
  ImVec2 p = ImGui::GetCursorScreenPos();
  float h = ImGui::GetTextLineHeight();
  ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + S(5), p.y + h * 0.5f), S(4.5f), Col(c));
  ImGui::Dummy(ImVec2(S(12), h));
}

void Chip(const char* text, const ImVec4& color, const char* icon) {
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImFont* f = fSmall;
  std::string label = icon ? std::string(icon) + "  " + text : std::string(text);
  ImVec2 ts = f->CalcTextSizeA(f->FontSize, FLT_MAX, 0, label.c_str());
  const float padX = S(10), h = f->FontSize + S(10);
  ImVec2 p = ImGui::GetCursorScreenPos();
  float y = p.y + (ImGui::GetFrameHeight() - h) * 0.5f;
  if (y < p.y) y = p.y;
  dl->AddRectFilled(ImVec2(p.x, y), ImVec2(p.x + ts.x + padX * 2, y + h), Col(color, gLight ? 0.12f : 0.16f), h * 0.5f);
  dl->AddText(f, f->FontSize, ImVec2(p.x + padX, y + S(5)), Col(color), label.c_str());
  ImGui::Dummy(ImVec2(ts.x + padX * 2, std::max(h, ImGui::GetFrameHeight())));
}

bool Callout(Tone tone, const char* icon, const char* text, const char* action) {
  ImVec4 c = ToneColor(tone);
  ImDrawList* dl = ImGui::GetWindowDrawList();
  ImVec2 p = ImGui::GetCursorScreenPos();
  float w = ImGui::GetContentRegionAvail().x;
  float actionW = 0;
  if (action) actionW = fMedium->CalcTextSizeA(fMedium->FontSize, FLT_MAX, 0, action).x + S(32) + S(16);
  float textW = w - S(52) - S(16) - actionW;
  ImVec2 ts = fBody->CalcTextSizeA(fBody->FontSize, FLT_MAX, textW, text);
  float h = std::max(ts.y, ImGui::GetFrameHeight()) + S(24);
  dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), Col(c, gLight ? 0.08f : 0.10f), S(12));
  dl->AddRect(p, ImVec2(p.x + w, p.y + h), Col(c, 0.35f), S(12));
  dl->AddText(fMedium, fMedium->FontSize * 1.1f, ImVec2(p.x + S(18), p.y + (h - fMedium->FontSize) * 0.5f - S(1)), Col(c),
              icon);
  ImGui::SetCursorScreenPos(ImVec2(p.x + S(52), p.y + (h - ts.y) * 0.5f));
  ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + textW);
  ImGui::TextUnformatted(text);
  ImGui::PopTextWrapPos();
  bool clicked = false;
  if (action) {
    ImGui::SetCursorScreenPos(ImVec2(p.x + w - actionW + S(4), p.y + (h - ImGui::GetFrameHeight() - S(2)) * 0.5f));
    ImGui::PushID(text);
    clicked = Button(action, tone == Tone::Bad ? Btn::Primary : Btn::Secondary);
    ImGui::PopID();
  }
  ImGui::SetCursorScreenPos(ImVec2(p.x, p.y + h + S(12)));
  ImGui::Dummy(ImVec2(0, 0));
  return clicked;
}

}  // namespace ui
