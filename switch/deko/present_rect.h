// Where a 4:3 picture goes in the window when it keeps its shape (- menu WIDESCREEN off). A full frame (450 of 480
// lines in play) is 4:3; a letterboxed cinematic (304 lines) is as wide as its lines make it and fills the width.
// The rule is RogueLeaderNX's (digdat0, src/runtime/gfx/resolution.h, a1bff94).
#pragma once
#include <cstdint>

struct PresentRect {
  uint32_t x, y, w, h;
};

inline PresentRect present_bars_rect(uint32_t winW, uint32_t winH, uint32_t srcW, uint32_t srcH) {
  if (!winW || !winH || !srcW || !srcH)
    return {0, 0, winW, winH};
  double aspect = 4.0 / 3.0;
  if (srcH < 0.85 * 0.75 * srcW)
    aspect = double(srcW) / srcH;
  uint32_t w = winW, h = uint32_t(winW / aspect + 0.5);
  if (h > winH) {
    h = winH;
    w = uint32_t(winH * aspect + 0.5);
  }
  return {(winW - w) / 2, (winH - h) / 2, w, h};
}
