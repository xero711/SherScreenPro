#pragma once
#include <windows.h>

namespace sher {
class Engine;
int run_ui(HINSTANCE instance, int show, Engine& engine);
}  // namespace sher
