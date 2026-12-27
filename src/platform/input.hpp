#pragma once

#include "imgui.h"

namespace esp {

void input_set_display(int width, int height, int rotation);
void input_init();
void input_shutdown();
void input_drain(ImGuiIO &io);
void update_hit_rects();

} // namespace esp
