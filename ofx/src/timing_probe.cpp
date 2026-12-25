// Exercise the exact CSV writer without a Resolve session or a GPU.
#include "ofx_timing.hpp"
#include <iostream>

int main() {
    using namespace spektralab::ofx;
    using namespace spektralab::ofx::diagnostics;
    if (!timing_log_path()) {
        std::cerr << "Set SPEKTRALAB_OFX_TIMING_LOG to a new test CSV path\n";
        return 2;
    }
    const std::wstring path(timing_log_path());
    if (_wputenv_s(L"SPEKTRALAB_OFX_TIMING_LOG", L"") ||
        !timing_log_path() || path != timing_log_path()) {
        std::cerr << "Timing destination changed after host environment update\n";
        return 1;
    }
    RenderStats stats;
    stats.engine_width = 960;
    stats.engine_height = 540;
    CallbackTiming first(1.0);
    first.effect_lock_acquired();
    {
        CallbackTiming second(2.0);
        second.effect_lock_acquired();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        second.finish(1920, 1080, RenderQuality::Preview, 0, 0, stats,
                      100, 0, true, false, true, 1, 1);
    }
    first.finish(1920, 1080, RenderQuality::Full, 0, 0, stats,
                 100, 0, false, false, true, 1, 1);
    std::cout << "OFX timing probe wrote two overlapping synthetic callbacks\n";
}
