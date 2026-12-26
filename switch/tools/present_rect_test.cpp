// present_rect.h: g++ -std=c++17 -o /tmp/t switch/tools/present_rect_test.cpp && /tmp/t
#undef NDEBUG
#include <cassert>
#include <cstdio>
#include "../deko/present_rect.h"

int main() {
  auto is = [](PresentRect r, uint32_t x, uint32_t y, uint32_t w, uint32_t h) { return r.x == x && r.y == y && r.w == w && r.h == h; };
  assert(is(present_bars_rect(1280, 720, 960, 720), 160, 0, 960, 720));   // menus, 480 lines at 1.5
  assert(is(present_bars_rect(1280, 720, 640, 450), 160, 0, 960, 720));   // play, 450 lines
  assert(is(present_bars_rect(1280, 720, 640, 304), 0, 56, 1280, 608));   // a letterboxed cinematic
  assert(is(present_bars_rect(1920, 1080, 960, 720), 240, 0, 1440, 1080));
  assert(is(present_bars_rect(1280, 720, 0, 0), 0, 0, 1280, 720));
  puts("present_rect: ok");
}
