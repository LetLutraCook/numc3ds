#ifndef NUMC3DS_PROFILER_SETTINGS_H
#define NUMC3DS_PROFILER_SETTINGS_H

enum ProfilerSetting {
    PROFILER_OVERLAY,
    PROFILER_CORNER,
    PROFILER_SCALE,
    PROFILER_OPACITY,
    PROFILER_FRAME_GRAPH,
    PROFILER_SCREEN,
    PROFILER_F3_BUTTONS,
    PROFILER_SETTING_COUNT
};

enum { PROFILER_OVERLAY_OFF, PROFILER_OVERLAY_FPS, PROFILER_OVERLAY_FULL, PROFILER_OVERLAY_F3 };
enum { F3_BUTTONS_OFF, F3_BUTTONS_DOWN, F3_BUTTONS_UP, F3_BUTTONS_L }; /* held while SELECT is pressed */
enum { PROFILER_SCREEN_BOTTOM, PROFILER_SCREEN_TOP };

int profiler_settings_get(ProfilerSetting setting);
void profiler_settings_set(ProfilerSetting setting, int value);
int profiler_settings_minimum(ProfilerSetting setting);
int profiler_settings_maximum(ProfilerSetting setting);
int profiler_settings_step(ProfilerSetting setting);
void profiler_settings_read_preference(const char *name, const char *value);
void profiler_settings_append_preferences(void *properties);

#endif
