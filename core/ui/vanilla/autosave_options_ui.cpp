#include "autosave_options_ui.h"
#include "../components/ui_option_row.h"
#include "../components/ui_slider.h"
#include "../framework/ui_localize.h"
#include "../framework/ui_runtime.h"
#include "../../settings/video_settings.h"
#include "../../world/autosave.h"

namespace {
void changed(void *, float value, void *) {
    video_settings_set(VIDEO_AUTOSAVE, static_cast<int>(value));
}

void caption(void *slider, char *text, unsigned capacity) {
    const int minutes = autosave_minutes(ui_stepped_slider_get_value(slider));
    char title[64];
    char choice[32];
    ui_localized_label(title, sizeof(title), "options.numc3ds.autosave", "Autosave");
    if (minutes) {
        char number[12]{};
        unsigned length = 0;
        append_int(number, sizeof(number), &length, minutes);
        const char *arguments[] = {number};
        ui_localized_format(choice, sizeof(choice), "options.numc3ds.autosaveMinutes", "%s min", arguments, 1);
    } else {
        ui_localized_label(choice, sizeof(choice), "options.off", "Off");
    }
    const char *arguments[] = {title, choice};
    ui_localized_format(text, capacity, "options.sliderLabelFormat", "%s: %s", arguments, 2);
}
}  // namespace

int autosave_options_ui_append_row(void *screen, UiSharedVector *rows) {
    int values[autosave_choices];
    for (unsigned index = 0; index < autosave_choices; index++) {
        values[index] = static_cast<int>(index);
    }
    UiShared control{};
    UiShared row{};
    if (!ui_stepped_slider_create_shared(screen, values, autosave_choices, video_settings_get(VIDEO_AUTOSAVE), changed,
                                         nullptr, &control)) {
        return 0;
    }
    int built = ui_option_row_create_shared(&control, "options.numc3ds.autosave", "Autosave", nullptr, &row);
    if (built) {
        built = ui_option_row_set_formatter(row.object, caption, control.object);
    }
    if (built) {
        reinterpret_cast<void (*)(void *, const UiShared *)>(SEAM_OptionsVector_push)(rows, &row);
    }
    ui_shared_release(&row);
    ui_shared_release(&control);
    return built;
}
