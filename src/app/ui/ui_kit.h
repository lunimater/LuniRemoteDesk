// LuniRemoteDesk design system: palette, fonts and widgets on top of Dear ImGui.
// Platform-neutral (only ImGui), so the same code renders in the app and in
// the offscreen preview tool used to check the design.
#pragma once
#include <imgui.h>

#include <functional>
#include <string>
#include <vector>

#include "icons.h"

namespace ui {

struct Palette {
  ImVec4 bg, sidebar, surface, surface2, border, text, muted, accent, accentSoft, onAccent, good, bad, warn;
};
extern Palette P;
extern bool gLight;
extern float gScale;

// Fonts (Inter + Lucide icons merged into each).
extern ImFont* fBody;      // 15px regular
extern ImFont* fMedium;    // 15px semibold
extern ImFont* fSmall;     // 13px regular
extern ImFont* fH2;        // 18px semibold
extern ImFont* fTitle;     // 26px bold
extern ImFont* fIconXL;    // 26px (icons in tiles)

void LoadFonts(float scale);
void ApplyTheme(bool light, float scale);
inline float S(float v) { return v * gScale; }
ImU32 Col(const ImVec4& c, float alpha = 1.f);
ImVec4 Mix(const ImVec4& a, const ImVec4& b, float t);

// Text helpers
void TextMuted(const char* fmt, ...);
void TextColored(const ImVec4& c, const char* fmt, ...);
void Wrapped(const char* text, const ImVec4& color);

// Navigation
bool NavItem(const char* icon, const char* label, bool selected, bool dot = false);

// Page structure
void PageHeader(const char* icon, const char* title, const char* subtitle);
bool Segmented(const char* id, const std::vector<std::string>& items, int& current, const std::vector<bool>& dots = {});
void BeginCard(const char* id, const char* icon = nullptr, const char* title = nullptr, const char* subtitle = nullptr);
void EndCard();

// Settings rows (inside a card): title + description on the left, control right.
void BeginRows(const char* id);
void Row(const char* title, const char* desc, const std::function<void()>& control, const char* note = nullptr);
void EndRows();
float ControlWidth();

// Controls
enum class Btn { Primary, Secondary, Danger, Ghost };
bool Button(const char* label, Btn kind = Btn::Secondary, ImVec2 size = ImVec2(0, 0));
bool IconButton(const char* icon, const char* tooltip, Btn kind = Btn::Ghost);
bool Toggle(const char* id, bool* v);
void Chip(const char* text, const ImVec4& color, const char* icon = nullptr);
void Dot(const ImVec4& c);

enum class Tone { Info, Good, Warn, Bad };
// A callout box. Returns true if its action button was clicked.
bool Callout(Tone tone, const char* icon, const char* text, const char* action = nullptr);

ImVec4 ToneColor(Tone t);

}  // namespace ui
