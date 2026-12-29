#include "autosave.h"
#include "../hook_manager.h"
#include "../seams.h"
#include "../settings/video_settings.h"

#include <cstddef>

namespace {
constexpr int choices[autosave_choices] = {0, 5, 10, 20, 40, 60};

/* MinecraftGame +0x258. the stages are 5 silent seconds, then messages with 20, 10, 5 and 1 minutes left and the last
   ten seconds. the save starts at stage 6, later ones do nothing */
struct AutosaveTimer {
    float seconds;
    unsigned stage;
    void *message;
    char text[0x100];
    int shown_second;
};
static_assert(offsetof(AutosaveTimer, shown_second) == 0x10C);

enum { STAGE_20_MINUTES = 1, STAGE_10_MINUTES, STAGE_5_MINUTES, STAGE_PARKED = 7 };
constexpr float silent_seconds = 5.f;

struct Countdown {
    AutosaveTimer *timer;
    int minutes;
    float wait;
};
constinit Countdown countdown{};
constinit NuMC3DS_Hook tick_hook{};
constinit NuMC3DS_Hook restart_hook{};

using TickFn = void(__attribute__((pcs("aapcs-vfp"))) *)(AutosaveTimer *, float);

unsigned first_stage(int minutes) {
    return minutes >= 20 ? STAGE_20_MINUTES : minutes == 10 ? STAGE_10_MINUTES : STAGE_5_MINUTES;
}

[[gnu::pcs("aapcs-vfp")]] void on_tick(AutosaveTimer *timer, float elapsed) {
    const int minutes = autosave_minutes(video_settings_get(VIDEO_AUTOSAVE));
    if (!minutes) {
        timer->stage = STAGE_PARKED;
        countdown = {};
        return;
    }
    if (countdown.timer != timer || countdown.minutes != minutes) {
        const int before_stages = minutes > 20 ? (minutes - 20) * 60 : 0;
        countdown = {timer, minutes, silent_seconds + static_cast<float>(before_stages)};
    }
    if (countdown.wait > 0.f) {
        timer->stage = STAGE_PARKED;
        countdown.wait -= elapsed;
        if (countdown.wait > 0.f) {
            return;
        }
        timer->stage = first_stage(minutes);
        timer->shown_second = -1;
        reinterpret_cast<void (*)(AutosaveTimer *)>(SEAM_AutosaveTimer_startStage)(timer);
    }
    reinterpret_cast<TickFn>(tick_hook.trampoline)(timer, elapsed);
}

/* after a save and when a world opens */
void on_restart(AutosaveTimer *timer) {
    reinterpret_cast<void (*)(AutosaveTimer *)>(restart_hook.trampoline)(timer);
    countdown = {};
}
}  // namespace

int autosave_minutes(int choice) {
    return static_cast<unsigned>(choice) < autosave_choices ? choices[choice] : 20;
}

int autosave_install() {
    const int result = hook_install_pair(&tick_hook, SEAM_AutosaveTimer_tick, reinterpret_cast<void *>(on_tick),
                                         0xE92D4070u, 0xE1A04000u);
    return result ? result
                  : hook_install_pair(&restart_hook, SEAM_AutosaveTimer_restart, reinterpret_cast<void *>(on_restart),
                                      0xE92D4070u, 0xE24DD018u);
}
