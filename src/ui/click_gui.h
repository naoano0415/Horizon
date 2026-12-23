#pragma once

#include "ui/hud.h"

namespace horizon {

class ClickGui {
public:
    static void Render(const FrameStats& stats);
    static void ShowToast(const char* msg);
};

} // namespace horizon
