#pragma once
#include <imgui.h>
#include <functional>

namespace david {

struct Theme;

namespace ui {
  // Flat button: no fill or border until hovered; `on` fills it with the accent. The icon is centered on its
  // drawn glyph box, not its advance, so every icon sits in the middle of the button.
  bool iconButton(const char* id, const char* icon, ImVec2 size, bool on = false, const char* tip = nullptr);
  // Icon plus a label, left aligned, for wide panels
  bool labelButton(const char* id, const char* icon, const char* label, ImVec2 size, bool on = false, const char* tip = nullptr);
  // Flat button with a picture drawn by draw(list, min, max, color) instead of a glyph
  bool drawnButton(const char* id, ImVec2 size, bool on, const char* tip,
                   const std::function<void(ImDrawList*, ImVec2, ImVec2, ImU32)>& draw);
  // Draws an icon centered in a rect
  void centeredIcon(ImDrawList* dl, const char* icon, ImVec2 min, ImVec2 max, ImU32 color);
  // Text centered in a rect at a given font size
  void centeredText(ImDrawList* dl, ImFont* font, float size, const char* text, ImVec2 min, ImVec2 max, ImU32 color);
  // Toggle shown as a flat icon button
  bool iconToggle(const char* id, const char* icon, bool& v, const char* tip);

  // A list row: full-width, exact highlight (selected / hovered) with the frame rounding. Returns the click;
  // min/max give the row rect for its content. overlap lets buttons drawn on top of the row take clicks.
  bool listRow(const char* id, bool selected, float height, ImVec2& min, ImVec2& max, bool overlap = false);
  // Icon + label inside a row, with the frame's left padding, vertically centered on one text line
  void rowLabel(const char* icon, const char* label, ImVec2 min, ImVec2 max, ImU32 color);

  // The accent colors used by `on` buttons, set from the theme
  void setAccent(ImVec4 accent, ImVec4 accentHover, ImVec4 onAccent);
  // The space above and below a text button's label, in pixels (the theme's buttonPadding at the display scale)
  void setButtonPadding(float pixels);
  // A text button: ImGui::Button with the theme's button height
  bool button(const char* label, ImVec2 size = { 0, 0 });
  // A dropdown drawn as one field with a chevron at its right end, in place of ImGui's arrow box (the
  // button color, which is the background's, around a triangle). Same use as ImGui::BeginCombo / Combo.
  bool beginCombo(const char* label, const char* preview, ImGuiComboFlags flags = 0);
  bool combo(const char* label, int* current, const char* const items[], int count);
  // A dialog's text button with a filled background: accent for the main action, the line color otherwise
  bool dialogButton(const char* label, bool primary, float width);

  // A bar slider with a number field after it (the Colors window's RGB / HSV rows), `width` wide in all (0 = the
  // rest of the row). colorAt(t) paints the bar from min (t = 0) to max (t = 1); without it the bar is a track
  // filled with the accent up to the value. step rounds the value (1 for whole numbers).
  bool band(const char* id, float& value, float min, float max, float step, float dpi,
            const std::function<ImVec4(float)>& colorAt = {}, float width = 0);
}

}
