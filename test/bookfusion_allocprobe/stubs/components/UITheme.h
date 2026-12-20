#pragma once
class GfxRenderer;
struct ProbeGui {
  void drawPopup(GfxRenderer&, const char*) {}
};
inline ProbeGui GUI;
