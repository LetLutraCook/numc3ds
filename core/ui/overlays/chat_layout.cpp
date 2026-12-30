#include "chat_layout.h"
#include "experience_hud.h"
#include "../../hook_manager.h"
#include "../../render/map/map_transform.h"
#include "../../settings/video_settings.h"
#include "../framework/ui_runtime.h"
#include "../framework/ui_types.h"
#include "../screens/chat/chat_ui.h"

namespace {
constexpr int screen_width = 320;
constexpr int screen_height = 240;
constexpr int bar_x = 6;
constexpr int bar_y = 2;
constexpr int bar_width = 308;
constexpr int hotbar_shift = 13;
constexpr int stock_ground_top = 41;
constexpr int panel_width = 260;
constexpr int panel_top = 54;
constexpr int panel_bottom = 213;
/* centers the 148 pixel map in the panel */
constexpr int map_shift_x = 27;
constexpr int map_shift_y = -28;
constexpr float armor_shift_x = -16.f;
constexpr int coordinates_right = 315;
constexpr int coordinates_y = 221;
constexpr int coordinates_max_width = 140;
/* drawn frames a message stays */
constexpr int message_hold = 90;
/* the buttons run past the right edge, so they look like tabs */
constexpr int button_x = 264;
constexpr int button_width = 60;
constexpr int button_height = 47;
constexpr int button_y[] = {58, 110, 162};

struct Bounds {
    int x, y, width, height;
};
constexpr Bounds stock_inventory{208, 80, 96, 48};
constexpr Bounds stock_crafting{208, 132, 96, 48};

struct HotbarTouchView {
    u8 reserved00[0x14];
    s16 x;
    s16 y;
};

/* the line under the hotbar, which shows the coordinates or a short message such as the held item's name */
struct HudTextView {
    u8 reserved00[0x24];
    int height;
    u8 reserved28[0x28];
    int queued;
    u8 reserved54[8];
    const char *text;
    u8 scrolling;
    u8 reserved61[3];
    int offset;
    int hold;
    u8 reserved6c[8];
    u8 finished;
};
static_assert(offsetof(HudTextView, text) == 0x5C);
static_assert(offsetof(HudTextView, scrolling) == 0x60);
static_assert(offsetof(HudTextView, hold) == 0x68);
static_assert(offsetof(HudTextView, finished) == 0x74);

using ComponentRender = void(__attribute__((pcs("aapcs-vfp"))) *)(void *, float);
using RenderBottom = void(__attribute__((pcs("aapcs-vfp"))) *)(void *, int, int, float);

constinit NuMC3DS_Hook bottom_hook{};
constinit NuMC3DS_Hook destroy_hook{};
constinit NuMC3DS_Hook touch_hook{};

struct LayoutState {
    void *screen;
    void *type_button;
    void *map_button;
    void *chat_button;
    bool active;
    bool map_open;
    UiCachedText coordinates;
    UiCachedText message;
};
constinit LayoutState state{};
/* kept between worlds */
constinit bool map_chosen{};

UiInGamePlayScreenView *hud_view(void *screen) {
    return static_cast<UiInGamePlayScreenView *>(screen);
}

void render_component(void *component, float x, float y, float tick) {
    if (!component) {
        return;
    }
    MapTransform transform;
    map_transform_push(&transform);
    map_transform_translate(&transform, x, y, 0.f);
    reinterpret_cast<ComponentRender>((*static_cast<void ***>(component))[3])(component, tick);
    map_transform_pop(&transform);
}

[[gnu::pcs("aapcs-vfp")]] void render_nothing(void *, float) {
}
constinit void *empty_vtable[4]{};
constinit void *empty_component = empty_vtable;

/* the stock drawing also does the held map and the markers, so it runs with everything but the map left out */
void render_map(void *screen, int x, int y, float tick) {
    auto *hud = hud_view(screen);
    /* the stock background moves along with the map, this is the part it leaves open on the left */
    ui_fill(screen, 0, stock_ground_top + map_shift_y, map_shift_x, screen_height + map_shift_y,
            reinterpret_cast<const Color *>(SEAM_InGamePlayScreen_groundColor));
    auto *inventory = static_cast<UiElementView *>(hud->inventory_button);
    auto *crafting = static_cast<UiElementView *>(hud->crafting_button);
    void *hotbar = hud->hotbar;
    void *text = hud->coordinate_text;
    const auto inventory_visible = inventory->visible;
    const auto crafting_visible = crafting->visible;
    hud->hotbar = hud->coordinate_text = &empty_component;
    inventory->visible = crafting->visible = 0;
    MapTransform transform;
    map_transform_push(&transform);
    map_transform_translate(&transform, static_cast<float>(map_shift_x), static_cast<float>(map_shift_y), 0.f);
    reinterpret_cast<RenderBottom>(bottom_hook.trampoline)(screen, x, y, tick);
    map_transform_pop(&transform);
    inventory->visible = inventory_visible;
    crafting->visible = crafting_visible;
    hud->hotbar = hotbar;
    hud->coordinate_text = text;
}

/* in the bottom right corner */
void render_status(void *screen, UiCachedText *cache, const char *text) {
    static constexpr Color white{1.f, 1.f, 1.f, 1.f};
    ui_cached_text_set(screen, cache, text);
    const int width = cache->width;
    if (width <= coordinates_max_width) {
        ui_cached_text_draw(screen, cache, static_cast<float>(coordinates_right - width), coordinates_y, 1, &white);
        return;
    }
    const float scale = static_cast<float>(coordinates_max_width) / static_cast<float>(width);
    ui_cached_text_draw_scaled(screen, cache, coordinates_right - coordinates_max_width, coordinates_y, 1, scale,
                               &white);
}

void render_coordinates(void *screen) {
    const auto *hud = hud_view(screen);
    char text[40]{};
    unsigned length = 0;
    append_int(text, sizeof(text), &length, hud->coordinates[0]);
    append(text, sizeof(text), &length, ",");
    append_int(text, sizeof(text), &length, hud->coordinates[1]);
    append(text, sizeof(text), &length, ",");
    append_int(text, sizeof(text), &length, hud->coordinates[2]);
    render_status(screen, &state.coordinates, text);
}

/* the message to show now, else null. runs the native line without its sliding, each text is there at once */
const char *next_message(void *component) {
    auto *line = static_cast<HudTextView *>(component);
    if (!line) {
        return nullptr;
    }
    for (int step = 0; step < 4; step++) {
        const bool sliding = line->scrolling;
        if (sliding) {
            line->offset = line->height;
        }
        reinterpret_cast<void (*)(void *)>(SEAM_HudText_tick)(line);
        if (sliding && line->hold > 0) {
            line->hold = message_hold;
        }
        if (!line->scrolling && (line->hold > 0 || !line->queued)) {
            break;
        }
    }
    return line->hold > 0 && line->text && *line->text ? line->text : nullptr;
}

void reset_shader_color() {
    reinterpret_cast<GuiShaderColorFn>(SEAM_GuiComponent_setShaderColor)(
        reinterpret_cast<void *>(SEAM_UiShaderColorGlobal), reinterpret_cast<const void *>(SEAM_UiWhiteColor));
}

[[gnu::pcs("aapcs-vfp")]] void render_bottom(void *screen, int x, int y, float tick) {
    if (!state.active || state.screen != screen || !ui_ingame_hud_ready(screen)) {
        reinterpret_cast<RenderBottom>(bottom_hook.trampoline)(screen, x, y, tick);
        return;
    }
    /* dark, so white and gray chat can be read */
    static constexpr Color ground{0.22f, 0.22f, 0.22f, 1.f};
    static constexpr Color divider{0.62f, 0.62f, 0.62f, 1.f};
    auto *hud = hud_view(screen);
    reset_shader_color();
    ui_fill(screen, 0, 0, screen_width, screen_height, &ground);
    if (state.map_open) {
        render_map(screen, x, y, tick);
        reset_shader_color();
    } else {
        chat_ui_draw_panel(screen, panel_top, panel_bottom);
    }
    render_component(hud->hotbar, 0.f, hotbar_shift, tick);
    experience_hud_draw_bar(screen, bar_x, bar_y, bar_width);
    ui_button_draw_native(screen, hud->inventory_button, x, y);
    ui_button_draw_native(screen, hud->crafting_button, x, y);
    ui_button_draw_native(screen, state.map_button, x, y);
    ui_button_draw_native(screen, state.chat_button, x, y);
    ui_fill(screen, 0, panel_bottom + 1, screen_width, panel_bottom + 2, &divider);
    reset_shader_color();
    render_component(hud->armor, armor_shift_x, 0.f, tick);
    if (const char *message = next_message(hud->coordinate_text)) {
        render_status(screen, &state.message, message);
    } else {
        render_coordinates(screen);
    }
}

/* the native check compares the touch with the hotbar's usual place */
int on_hotbar_touch(void *gui) {
    auto *touch = static_cast<HotbarTouchView *>(gui);
    const bool shifted = state.active;
    if (shifted) {
        touch->y = static_cast<s16>(touch->y - hotbar_shift);
    }
    const int result = reinterpret_cast<int (*)(void *)>(touch_hook.trampoline)(gui);
    if (shifted) {
        touch->y = static_cast<s16>(touch->y + hotbar_shift);
    }
    return result;
}

void *on_destroy(void *screen) {
    if (state.screen == screen) {
        ui_cached_text_reset(&state.coordinates);
        ui_cached_text_reset(&state.message);
        state = {};
    }
    return reinterpret_cast<void *(*)(void *)>(destroy_hook.trampoline)(screen);
}

void place(void *button, const Bounds &bounds) {
    ui_hud_button_set_bounds(button, bounds.x, bounds.y, bounds.width, bounds.height);
}

bool create_buttons(void *screen) {
    state.type_button = ui_create_button(screen, CHAT, 0, panel_top, panel_width, panel_bottom - panel_top, "", 1,
                                         UI_SCREEN_BOTTOM);
    state.map_button = ui_create_hud_button(screen, CHAT, button_x, button_y[2], button_width, button_height, 1,
                                            UI_HUD_ICON_MAP);
    state.chat_button = ui_create_hud_button(screen, CHAT, button_x, button_y[2], button_width, button_height, 1,
                                             UI_HUD_ICON_CHAT);
    void *buttons[] = {state.type_button, state.map_button, state.chat_button};
    bool created = true;
    for (void *button : buttons) {
        if (button) {
            ui_button_set_manual_render(button, 1);
        } else {
            created = false;
        }
    }
    return created;
}

void show(void *button, bool visible) {
    if (button) {
        ui_element_set_visible(button, visible);
    }
}
}  // namespace

bool chat_layout_active() {
    /* a server only chooses the chests */
    return video_settings_get(VIDEO_GUI_LAYOUT) == VIDEO_GUI_CHAT;
}

bool chat_layout_shows_chat() {
    return state.active && !state.map_open;
}

void chat_layout_update(void *screen, void *chat_button, void *pause_button) {
    if (state.screen != screen) {
        ui_cached_text_reset(&state.coordinates);
        ui_cached_text_reset(&state.message);
        state = {};
        state.screen = screen;
    }
    bool active = chat_layout_active();
    if (active == state.active && (!active || state.map_open == map_chosen)) {
        return;
    }
    auto *hud = hud_view(screen);
    if (!hud->inventory_button || !hud->crafting_button) {
        return;
    }
    if (active && !state.type_button && !create_buttons(screen)) {
        active = false;
    }
    place(hud->inventory_button, active ? Bounds{button_x, button_y[0], button_width, button_height} : stock_inventory);
    place(hud->crafting_button, active ? Bounds{button_x, button_y[1], button_width, button_height} : stock_crafting);
    show(chat_button, !active);
    show(pause_button, !active);
    show(state.type_button, active && !map_chosen);
    show(state.map_button, active && !map_chosen);
    show(state.chat_button, active && map_chosen);
    state.active = active;
    state.map_open = active && map_chosen;
}

ChatLayoutPress chat_layout_press(void *screen, void *button) {
    if (!button || state.screen != screen || !state.active) {
        return CHAT_LAYOUT_PRESS_NONE;
    }
    if (button == state.type_button) {
        return CHAT_LAYOUT_PRESS_TYPE;
    }
    if (button == state.map_button || button == state.chat_button) {
        map_chosen = button == state.map_button;
        ui_play_button_sound(screen);
        return CHAT_LAYOUT_PRESS_HANDLED;
    }
    return CHAT_LAYOUT_PRESS_NONE;
}

int chat_layout_install() {
    empty_vtable[3] = reinterpret_cast<void *>(render_nothing);
    int result = hook_install_layer_pair(&bottom_hook, SEAM_InGamePlayScreen_renderBottomScreen,
                                         reinterpret_cast<void *>(render_bottom), 0xE92D4FF0u, 0xE1A05000u);
    if (!result) {
        result = hook_install_layer_pair(&destroy_hook, SEAM_HudScreen_destructor, reinterpret_cast<void *>(on_destroy),
                                         0xE59F23D4u, 0xE92D41F0u);
    }
    if (!result) {
        result = hook_install_pair(&touch_hook, SEAM_GuiData_selectTouchedHotbarSlot,
                                   reinterpret_cast<void *>(on_hotbar_touch), 0xE92D4070u, 0xE1A04000u);
    }
    return result;
}
