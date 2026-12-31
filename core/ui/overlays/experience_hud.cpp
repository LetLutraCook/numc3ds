#include "experience_hud.h"
#include "hud_quad.h"
#include "chat_layout.h"
#include "../../game_views.h"
#include "../../hook_manager.h"
#include "../../render/map/map_transform.h"
#include "../framework/ui_runtime.h"
#include "../framework/ui_screen_stack.h"
#include "../screens/chat/chat_ui.h"

namespace {
constexpr int original_bar_width = 364;
constexpr Color experience_color{0.5f, 1.0f, 0.125f, 1.0f};

struct ExperienceComponent {
    void *vtable;
    void *game;
    int x;
    int y;
    u32 reserved10;
    HudQuadVector quads;
    float fraction;
};

/* chat layout: health, level and food along the lower edge of the top screen */
constexpr float chat_status_shift = 206.f;
constexpr float chat_air_shift = -20.f;
constexpr float chat_jump_shift = -36.f;
constexpr int chat_heart_row = 20;
constexpr float chat_level_scale = 2.f;
constexpr float chat_level_y = 217.f;

struct HudExperienceView {
    u8 reserved00[0x90];
    void *health;
    void *armor;
    void *food;
    void *air;
    ExperienceComponent *experience;
};

static_assert(sizeof(HudQuad) == 0x20);
static_assert(offsetof(ExperienceComponent, quads) == 0x14);
static_assert(offsetof(ExperienceComponent, fraction) == 0x20);
static_assert(sizeof(ExperienceComponent) == 0x24);
static_assert(offsetof(HudExperienceView, health) == 0x90);
static_assert(offsetof(HudExperienceView, food) == 0x98);
static_assert(offsetof(HudExperienceView, experience) == 0xA0);

using ComponentRender = void(__attribute__((pcs("aapcs-vfp"))) *)(void *, float);

constinit NuMC3DS_Hook destroy_hook{};
constinit UiCachedText level_text{};
constinit void *level_owner{};

void render_component(void *component, float tick) {
    reinterpret_cast<ComponentRender>((*static_cast<void ***>(component))[3])(component, tick);
}

/* menus show their button hints along the lower edge */
bool chat_status_visible() {
    void *screen = chat_ui_current_screen();
    return screen && ui_screen_on_top(screen);
}

void render_shifted(void *component, float tick, float y) {
    MapTransform transform;
    map_transform_push(&transform);
    map_transform_translate(&transform, 0.f, y, 0.f);
    render_component(component, tick);
    map_transform_pop(&transform);
}

[[gnu::pcs("aapcs-vfp")]] void render_top_status(void *component, float tick) {
    if (chat_layout_active()) {
        if (chat_status_visible()) {
            render_shifted(component, tick, chat_status_shift);
        }
    } else {
        render_component(component, tick);
    }
}

/* extra rows of hearts go upwards when the first one sits at the lower edge */
[[gnu::pcs("aapcs-vfp")]] void render_top_health(void *component, float tick) {
    if (!chat_layout_active()) {
        render_top_status(component, tick);
        return;
    }
    if (!chat_status_visible()) {
        return;
    }
    const auto *health = static_cast<const ExperienceComponent *>(component);
    int lowest = health->y;
    for (const HudQuad *quad = health->quads.begin; quad != health->quads.end; quad++) {
        if (quad->y > lowest) {
            lowest = quad->y;
        }
    }
    const int rows = (lowest - health->y + chat_heart_row / 4) / chat_heart_row;
    render_shifted(component, tick, chat_status_shift - static_cast<float>(rows * chat_heart_row));
}

[[gnu::pcs("aapcs-vfp")]] void render_top_armor(void *component, float tick) {
    if (!chat_layout_active()) {
        render_component(component, tick);
    }
}

[[gnu::pcs("aapcs-vfp")]] void render_top_air(void *component, float tick) {
    render_shifted(component, tick, chat_layout_active() ? chat_air_shift : 0.f);
}

[[gnu::pcs("aapcs-vfp")]] void render_top_jump(void *component, float tick) {
    render_shifted(component, tick, chat_layout_active() ? chat_jump_shift : 0.f);
}

void draw_level(void *screen, void *player, float center, float y, float scale) {
    const int level = reinterpret_cast<int (*)(void *)>(SEAM_Player_getExperienceLevel)(player);
    if (level <= 0) {
        return;
    }
    char text[16]{};
    unsigned length = 0;
    append_int(text, sizeof(text), &length, level);
    if (level_owner != screen) {
        ui_cached_text_reset(&level_text);
        level_owner = screen;
    }
    ui_cached_text_set(screen, &level_text, text);
    const float width = static_cast<float>(level_text.width) * scale;
    ui_cached_text_draw_scaled(screen, &level_text, center - width / 2, y, 1, scale, &experience_color);
}

/* the player, or null when their game mode has no experience */
void *experience_player(void *game) {
    void *player = game ? reinterpret_cast<void *(*)(void *)>(SEAM_Player_getPlayer)(game) : nullptr;
    if (player &&
        reinterpret_cast<int (*)(void *)>((*static_cast<void ***>(player))[0x278 / sizeof(void *)])(player)) {
        return nullptr;
    }
    return player;
}

[[gnu::pcs("aapcs-vfp")]] void render_top_experience(void *component, float tick) {
    if (!chat_layout_active()) {
        render_top_status(component, tick);
        return;
    }
    void *screen = chat_ui_current_screen();
    void *player = experience_player(static_cast<ExperienceComponent *>(component)->game);
    if (chat_status_visible() && player) {
        draw_level(screen, player, 200.f, chat_level_y, chat_level_scale);
    }
}
}  // namespace

bool experience_hud_draw_bar(void *screen, int x, int y, int width) {
    auto *component = static_cast<HudExperienceView *>(screen)->experience;
    auto *game = static_cast<MinecraftGameView *>(ui_screen_game(screen));
    if (!component || !experience_player(game)) {
        return false;
    }
    const auto &original = component->quads;
    if (!original.begin || original.end - original.begin != 2) {
        return false;
    }
    HudQuad quads[2];
    const int original_x = component->x - original_bar_width / 2;
    for (unsigned i = 0; i < 2; ++i) {
        quads[i] = original.begin[i];
        quads[i].x -= original_x;
        quads[i].y -= component->y;
    }
    HudQuadVector vector{quads, quads + 2, quads + 2};
    void *gui = game->inventory_selection;
    reinterpret_cast<GuiShaderColorFn>(SEAM_GuiComponent_setShaderColor)(
        reinterpret_cast<void *>(SEAM_UiShaderColorGlobal), reinterpret_cast<const void *>(SEAM_UiWhiteColor));
    MapTransform bar_transform;
    map_transform_push(&bar_transform);
    map_transform_translate(&bar_transform, static_cast<float>(x), static_cast<float>(y), 0.f);
    map_transform_scale(&bar_transform, static_cast<float>(width) / original_bar_width);
    reinterpret_cast<void (*)(void *, void *, const HudQuadVector *)>(SEAM_HudComponent_drawQuads)(
        component, static_cast<u8 *>(gui) + SEAM_GuiData_iconsTextureOffset, &vector);
    map_transform_pop(&bar_transform);
    return true;
}

namespace {
void *destroy(void *screen) {
    if (level_owner == screen) {
        ui_cached_text_reset(&level_text);
        level_owner = nullptr;
    }
    return reinterpret_cast<void *(*)(void *)>(destroy_hook.trampoline)(screen);
}
}  // namespace

int experience_hud_install() {
    int result = 0;
    const struct {
        u32 call;
        ComponentRender render;
    } top_components[] = {
        {SEAM_HudScreen_renderHealthCall, render_top_health},
        {SEAM_HudScreen_renderArmorCall, render_top_armor},
        {SEAM_HudScreen_renderFoodCall, render_top_status},
        {SEAM_HudScreen_renderAirCall, render_top_air},
        {SEAM_HudScreen_renderExperienceCall, render_top_experience},
        {SEAM_HudScreen_renderMountHealthCall, render_top_air},
        {SEAM_HudScreen_renderMountJumpCall, render_top_jump},
    };
    for (const auto &component : top_components) {
        if (!result) {
            result = hook_manager_patch_call(component.call, 0xE12FFF31u, reinterpret_cast<u32>(component.render));
        }
    }
    if (!result) {
        result = hook_install_layer_pair(&destroy_hook, SEAM_HudScreen_destructor, destroy, 0xE59F23D4u, 0xE92D41F0u);
    }
    return result;
}
