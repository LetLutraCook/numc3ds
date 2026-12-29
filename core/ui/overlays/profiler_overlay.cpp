#include <atomic>
#include "f3_lines.h"
#include "profiler_overlay.h"
#include "ui_runtime.h"
#include "seams.h"
#include "rt.h"
#include "../../hook_manager.h"
#include "../../runtime/system_tick.h"
#include "../../settings/profiler_settings.h"
#include "../../state.h"

enum {
    TICKS_PER_SECOND = 268111856u,
    RESET_GAP_SECONDS = 5,
    TOP_DISPLAY = 0x400,
    PRESENT_STATE_OFFSET = 388,
    PRESENT_STATE_COUNT = 3,
    PRESENT_READY = 2,
    GRAPH_SAMPLES = 32,
    GRAPH_MAX_MS = 100,
    GRAPH_SLOW_MS = 34,
    HEAP_COUNT = 3,
    MAIN_ARENA_OFFSET = 0x10,
    GRAPHICS_ARENA_OFFSET = 0x14,
    STREAMING_ARENA_OFFSET = 0x1C,
    ARENA_MUTEX_OFFSET = 0x58,
    ARENA_FREE_HEAD_OFFSET = 0x3C,
    FREE_NODE_SIZE = 1,
    FREE_NODE_NEXT = 3,
    FONT_LINE_HEIGHT = 14,
    MAX_LINES = 6,
    BOTTOM_MAX_WIDTH = 312,
    TOP_MAX_WIDTH = 392,
    GRAPH_WIDTH = 96,
    GRAPH_HEIGHT = 34,
    INPUT_BUTTONS = 0x168,
    BUTTON_SELECT = 0x4,
    BUTTON_UP = 0x40,
    BUTTON_DOWN = 0x80,
    BUTTON_L = 0x200,
    CONTROLLERS = 4,
    F3_REFRESH_FRAMES = 4, /* laying out text costs more than drawing it */
};

/* adapted from DebugOverlay, OverlayMetrics, and AdvancedOverlay in the Old 3DS patcher, count presented
   frames in VBlank after checking the render device's ready state */

struct FrameStats {
    u64 last_tick;
    u64 window_start;
    u32 window_frames;
    u32 window_peak_ticks;
    u32 fps_tenths;
    u32 average_ms_tenths;
    u32 peak_ms_tenths;
    u32 initialized;
    u32 valid;
};

struct FrameSnapshot {
    u32 fps_tenths;
    u32 average_ms_tenths;
    u32 peak_ms_tenths;
    u32 valid;
};

/* VBlank publishes under an odd/even sequence, the main thread drops a torn read */
struct OverlayState {
    FrameStats frames;
    std::atomic<u32> published[4];
    std::atomic<u32> sequence;
    u32 read_sequence;
    u32 heap_bytes[HEAP_COUNT * 2];
    u32 heap_valid;
    u32 largest[HEAP_COUNT];
    std::atomic<u32> intervals[GRAPH_SAMPLES];
    std::atomic<u32> cursor;
};

using VblankFn = void *(*)(unsigned);
using RenderBottomFn = void(__attribute__((pcs("aapcs-vfp"))) *)(void *, int, int, float);
using TessellatorVertexFn = void(__attribute__((pcs("aapcs-vfp"))) *)(void *, float, float, float);
using ReadHeapsFn = void (*)(u32 *, u32 *, u32 *, u32 *, u32 *, u32 *);

constinit static NuMC3DS_Hook vblank_hook{}, render_hook{}, gate_hook{}, bottom_hook{}, destroy_hook{};
constinit static OverlayState state{};
constinit static std::atomic<void *> hud{};
constinit static UiCachedText lines[MAX_LINES]{};
constinit static UiCachedText f3_lines[F3_LINES + 1]{};
constinit static unsigned f3_age{};
constinit static unsigned f3_count{};
constinit static float f3_scale{};
constinit static int f3_width{}, f3_split{};
constinit static int max_width{BOTTOM_MAX_WIDTH};

static int update_frame_stats(FrameStats *stats, u64 tick) {
    u64 interval = tick - stats->last_tick;
    if (!stats->initialized || tick < stats->last_tick ||
        interval > static_cast<u64>(TICKS_PER_SECOND) * RESET_GAP_SECONDS) {
        *stats = (FrameStats){.last_tick = tick,
                              .window_start = tick,
                              .window_frames = {},
                              .window_peak_ticks = {},
                              .fps_tenths = {},
                              .average_ms_tenths = {},
                              .peak_ms_tenths = {},
                              .initialized = 1,
                              .valid = {}};
        return 0;
    }
    if (!interval) {
        return 0;
    }
    stats->last_tick = tick;
    stats->window_frames++;
    if (interval > stats->window_peak_ticks) {
        stats->window_peak_ticks = static_cast<u32>(interval);
    }
    u64 elapsed = tick - stats->window_start;
    if (elapsed < TICKS_PER_SECOND) {
        return 0;
    }
    float elapsed_ticks = static_cast<float>(static_cast<u32>(elapsed));
    float frame_count = static_cast<float>(stats->window_frames);
    float rate = frame_count * (10.0f * static_cast<int>(TICKS_PER_SECOND)) / elapsed_ticks;
    stats->fps_tenths = static_cast<u32>((rate > 9999.0f ? 9999.0f : rate) + 0.5f);
    stats->average_ms_tenths =
        static_cast<u32>(elapsed_ticks / frame_count * (10000.0f / static_cast<int>(TICKS_PER_SECOND)) + 0.5f);
    stats->peak_ms_tenths = static_cast<u32>(
        static_cast<float>(stats->window_peak_ticks) * (10000.0f / static_cast<int>(TICKS_PER_SECOND)) + 0.5f);
    stats->valid = 1;
    stats->window_frames = 0;
    stats->window_peak_ticks = 0;
    stats->window_start = tick;
    return 1;
}

static int frame_ready_to_present() {
    const u8 *device = *reinterpret_cast<const u8 *const volatile *>(SEAM_DisplayContext_instance);
    if (!device) {
        return 0;
    }
    for (unsigned i = 0; i < PRESENT_STATE_COUNT; i++) {
        if (device[PRESENT_STATE_OFFSET + i] == PRESENT_READY) {
            return 1;
        }
    }
    return 0;
}

static void record_interval(u64 tick) {
    u64 interval = tick - state.frames.last_tick;
    if (!profiler_settings_get(PROFILER_FRAME_GRAPH) || !state.frames.initialized || tick < state.frames.last_tick ||
        !interval || interval > static_cast<u64>(TICKS_PER_SECOND) * RESET_GAP_SECONDS) {
        return;
    }
    u32 cursor = std::atomic_load_explicit(&state.cursor, std::memory_order_relaxed);
    u32 ms = static_cast<u32>(
        static_cast<float>(static_cast<u32>(interval)) * (1000.0f / static_cast<int>(TICKS_PER_SECOND)) + 0.5f);
    std::atomic_store_explicit(&state.intervals[cursor % GRAPH_SAMPLES], ms, std::memory_order_relaxed);
    std::atomic_store_explicit(&state.cursor, cursor + 1, std::memory_order_release);
}

static void publish() {
    u32 sequence = std::atomic_load_explicit(&state.sequence, std::memory_order_relaxed);
    std::atomic_store_explicit(&state.sequence, sequence + 1, std::memory_order_seq_cst);
    std::atomic_store_explicit(&state.published[0], state.frames.fps_tenths, std::memory_order_relaxed);
    std::atomic_store_explicit(&state.published[1], state.frames.average_ms_tenths, std::memory_order_relaxed);
    std::atomic_store_explicit(&state.published[2], state.frames.peak_ms_tenths, std::memory_order_relaxed);
    std::atomic_store_explicit(&state.published[3], state.frames.valid, std::memory_order_relaxed);
    std::atomic_store_explicit(&state.sequence, sequence + 2, std::memory_order_release);
}

/* runs on the display callback thread, the ready state is read before the
   native callback promotes it */
static void *on_vblank(unsigned display) {
    int new_frame = display == TOP_DISPLAY && frame_ready_to_present();
    void *result = (reinterpret_cast<VblankFn>(vblank_hook.trampoline))(display);
    if (!new_frame) {
        return result;
    }
    if (profiler_settings_get(PROFILER_OVERLAY) == PROFILER_OVERLAY_OFF) {
        state.frames.initialized = 0;
        return result;
    }
    u64 tick = system_tick();
    record_interval(tick);
    if (update_frame_stats(&state.frames, tick) || !state.frames.valid) {
        publish();
    }
    return result;
}

static int read_published(FrameSnapshot *snapshot, u32 *sequence_out) {
    u32 sequence = std::atomic_load_explicit(&state.sequence, std::memory_order_acquire);
    if (sequence & 1u) {
        return 0;
    }
    snapshot->fps_tenths = std::atomic_load_explicit(&state.published[0], std::memory_order_relaxed);
    snapshot->average_ms_tenths = std::atomic_load_explicit(&state.published[1], std::memory_order_relaxed);
    snapshot->peak_ms_tenths = std::atomic_load_explicit(&state.published[2], std::memory_order_relaxed);
    snapshot->valid = std::atomic_load_explicit(&state.published[3], std::memory_order_relaxed);
    std::atomic_thread_fence(std::memory_order_acquire);
    *sequence_out = sequence;
    return sequence == std::atomic_load_explicit(&state.sequence, std::memory_order_relaxed);
}

int profiler_overlay_frame_metrics(unsigned *fps_tenths, unsigned *average_ms_tenths) {
    FrameSnapshot snapshot;
    u32 sequence;
    if (profiler_settings_get(PROFILER_OVERLAY) == PROFILER_OVERLAY_OFF || !read_published(&snapshot, &sequence) ||
        !snapshot.valid) {
        return 0;
    }
    *fps_tenths = snapshot.fps_tenths;
    *average_ms_tenths = snapshot.average_ms_tenths;
    return 1;
}

static u32 largest_free_block(void *arena) {
    void *mutex = static_cast<u8 *>(arena) + ARENA_MUTEX_OFFSET;
    u32 largest = 0;
    (reinterpret_cast<void (*)(void *)>(SEAM_SdkRecursiveMutex_lock))(mutex);
    for (const u32 *node =
             *reinterpret_cast<const u32 *const *>(static_cast<const u8 *>(arena) + ARENA_FREE_HEAD_OFFSET);
         node; node = reinterpret_cast<const u32 *>(node[FREE_NODE_NEXT])) {
        if (node[FREE_NODE_SIZE] > largest) {
            largest = node[FREE_NODE_SIZE];
        }
    }
    (reinterpret_cast<void (*)(void *)>(SEAM_SdkRecursiveMutex_unlock))(mutex);
    return largest;
}

static void refresh_heaps() {
    const u8 *heaps = reinterpret_cast<const u8 *>(SEAM_GameHeap_state);
    void *arenas[HEAP_COUNT] = {*reinterpret_cast<void *const *>(heaps + MAIN_ARENA_OFFSET),
                                *reinterpret_cast<void *const *>(heaps + GRAPHICS_ARENA_OFFSET),
                                *reinterpret_cast<void *const *>(heaps + STREAMING_ARENA_OFFSET)};
    state.heap_valid = arenas[0] && arenas[1] && arenas[2];
    if (!state.heap_valid) {
        return;
    }
    u32 *bytes = state.heap_bytes;
    (reinterpret_cast<ReadHeapsFn>(SEAM_GameHeap_getArenaFreeAndUsedBytes))(&bytes[0], &bytes[1], &bytes[2], &bytes[3],
                                                                            &bytes[4], &bytes[5]);
    for (unsigned i = 0; i < HEAP_COUNT; i++) {
        state.largest[i] = largest_free_block(arenas[i]);
    }
}

static void append_tenths(char *text, unsigned capacity, unsigned *length, u32 value) {
    append_int(text, capacity, length, static_cast<int>(value / 10u));
    append(text, capacity, length, ".");
    append_int(text, capacity, length, static_cast<int>(value % 10u));
}

static u32 mib_tenths(u32 bytes) {
    return static_cast<u32>(static_cast<float>(bytes) * (10.0f / 1048576.0f));
}

static void format_timing(char *text, unsigned capacity, const FrameSnapshot *stats, int peak) {
    unsigned length = 0;
    text[0] = 0;
    append(text, capacity, &length, peak ? "Peak " : "FPS ");
    if (!stats->valid) {
        append(text, capacity, &length, "--");
        return;
    }
    append_tenths(text, capacity, &length, peak ? stats->peak_ms_tenths : stats->fps_tenths);
    if (!peak) {
        append(text, capacity, &length, " | ");
        append_tenths(text, capacity, &length, stats->average_ms_tenths);
    }
    append(text, capacity, &length, " ms");
}

static void format_heap(char *text, unsigned capacity, const char *label, u32 free_bytes, u32 used_bytes) {
    unsigned length = 0;
    text[0] = 0;
    append(text, capacity, &length, label);
    if (!state.heap_valid || used_bytes > 0xFFFFFFFFu - free_bytes) {
        append(text, capacity, &length, "--");
        return;
    }
    append_tenths(text, capacity, &length, mib_tenths(used_bytes));
    append(text, capacity, &length, " / ");
    append_tenths(text, capacity, &length, mib_tenths(free_bytes + used_bytes));
    append(text, capacity, &length, " MiB");
}

static void format_largest(char *text, unsigned capacity) {
    unsigned length = 0;
    text[0] = 0;
    append(text, capacity, &length, "Largest M/G/S ");
    for (unsigned i = 0; i < HEAP_COUNT; i++) {
        if (i) {
            append(text, capacity, &length, "/");
        }
        append_tenths(text, capacity, &length, mib_tenths(state.largest[i]));
    }
    append(text, capacity, &length, " MiB");
}

static void draw_frame_graph(float x, float y, float scale) {
    static constexpr Color normal = {0.55f, 0.9f, 0.55f, 0.9f};
    static constexpr Color slow = {1.0f, 0.45f, 0.25f, 0.9f};
    static constexpr Color guide = {0.7f, 0.7f, 1.0f, 0.8f};
    void *tessellator = reinterpret_cast<void *>(SEAM_UiTessellator);
    float previous[4];
    cp(previous, reinterpret_cast<const void *>(SEAM_UiShaderColorGlobal), sizeof(previous));
    u32 cursor = std::atomic_load_explicit(&state.cursor, std::memory_order_acquire);
    (reinterpret_cast<GuiShaderColorFn>(SEAM_GuiComponent_setShaderColor))(
        reinterpret_cast<void *>(SEAM_UiShaderColorGlobal), reinterpret_cast<const void *>(SEAM_UiWhiteColor));
    (reinterpret_cast<TessellatorBeginFn>(SEAM_Tessellator_beginMaxVertices))(tessellator, (GRAPH_SAMPLES + 1) * 4);
    for (unsigned i = 0; i <= GRAPH_SAMPLES; i++) {
        int is_guide = i == GRAPH_SAMPLES;
        u32 interval =
            std::atomic_load_explicit(&state.intervals[(cursor + i) % GRAPH_SAMPLES], std::memory_order_relaxed);
        float height =
            static_cast<float>(interval > static_cast<int>(GRAPH_MAX_MS) ? static_cast<int>(GRAPH_MAX_MS) : interval) *
            0.3f;
        float left = is_guide ? x : x + static_cast<float>(i) * 3.0f * scale;
        float top = y + (is_guide ? 20.0f : 30.0f - height) * scale;
        float right = is_guide ? x + static_cast<float>(GRAPH_WIDTH) * scale : left + 2.0f * scale;
        float bottom = is_guide ? top + scale : y + 30.0f * scale;
        const Color *color = &normal;
        if (is_guide) {
            color = &guide;
        } else if (interval > GRAPH_SLOW_MS) {
            color = &slow;
        }
        (reinterpret_cast<void (*)(void *, const Color *)>(SEAM_Tessellator_color))(tessellator, color);
        (reinterpret_cast<TessellatorVertexFn>(SEAM_Tessellator_vertex))(tessellator, left, bottom, 0.0f);
        (reinterpret_cast<TessellatorVertexFn>(SEAM_Tessellator_vertex))(tessellator, right, bottom, 0.0f);
        (reinterpret_cast<TessellatorVertexFn>(SEAM_Tessellator_vertex))(tessellator, right, top, 0.0f);
        (reinterpret_cast<TessellatorVertexFn>(SEAM_Tessellator_vertex))(tessellator, left, top, 0.0f);
    }
    (reinterpret_cast<void (*)(void *, void *)>(SEAM_Tessellator_drawImmediate))(
        tessellator, reinterpret_cast<void *>(SEAM_UiGuiMaterial));
    (reinterpret_cast<GuiShaderColorFn>(SEAM_GuiComponent_setShaderColor))(
        reinterpret_cast<void *>(SEAM_UiShaderColorGlobal), previous);
}

static void draw_overlay(void *screen, int mode, const FrameSnapshot *snapshot) {
    static constexpr Color accent = {0.73f, 0.73f, 1.0f, 1.0f};
    static constexpr Color white = {1.0f, 1.0f, 1.0f, 1.0f};
    static const char *const labels[HEAP_COUNT] = {"Main ", "Gfx ", "Stream "};
    char text[64];
    unsigned count = mode == static_cast<int>(PROFILER_OVERLAY_FULL) ? static_cast<int>(MAX_LINES) : 1u;
    format_timing(text, sizeof(text), snapshot, 0);
    ui_cached_text_set(screen, &lines[0], text);
    if (count == MAX_LINES) {
        format_timing(text, sizeof(text), snapshot, 1);
        ui_cached_text_set(screen, &lines[1], text);
        for (unsigned i = 0; i < HEAP_COUNT; i++) {
            format_heap(text, sizeof(text), labels[i], state.heap_bytes[i * 2], state.heap_bytes[i * 2 + 1]);
            ui_cached_text_set(screen, &lines[i + 2], text);
        }
        format_largest(text, sizeof(text));
        ui_cached_text_set(screen, &lines[5], text);
    }

    float scale = static_cast<float>(profiler_settings_get(PROFILER_SCALE)) * 0.01f;
    float opacity = static_cast<float>(profiler_settings_get(PROFILER_OPACITY)) * 0.01f;
    int corner = profiler_settings_get(PROFILER_CORNER);
    int graph = profiler_settings_get(PROFILER_FRAME_GRAPH) != 0;
    int width = 0;
    for (unsigned i = 0; i < count; i++) {
        int line_width = ui_cached_text_width_scaled(screen, &lines[i], scale);
        if (line_width > width) {
            width = line_width;
        }
    }
    if (width > max_width) {
        scale *= static_cast<float>(max_width) / static_cast<float>(width);
        width = max_width;
    }
    if (graph && width < static_cast<int>(static_cast<int>(GRAPH_WIDTH) * scale)) {
        width = static_cast<int>(static_cast<int>(GRAPH_WIDTH) * scale);
    }
    int height =
        static_cast<int>(static_cast<float>(count * FONT_LINE_HEIGHT + (graph ? GRAPH_HEIGHT : 0)) * scale) + 3;
    int left = (corner & 1) ? max_width - width : 1;
    int top = (corner & 2) ? 239 - height : 1;
    Color background = {20.0f / 255.0f, 20.0f / 255.0f, 20.0f / 255.0f, opacity};
    ui_fill(screen, left, top, left + width + 7, top + height - 1, &background);
    for (unsigned i = 0; i < count; i++) {
        ui_cached_text_draw_scaled(screen, &lines[i], static_cast<float>(left) + 3.0f,
                                   static_cast<float>(top) + 3.0f + static_cast<float>(i * FONT_LINE_HEIGHT) * scale,
                                   1.0f, scale, i == 0 ? &accent : &white);
    }
    if (graph) {
        draw_frame_graph(static_cast<float>(left) + 3.0f,
                         static_cast<float>(top) + 3.0f + static_cast<float>(count * FONT_LINE_HEIGHT) * scale, scale);
    }
}

/* the angles join the direction while they fit. once they did not they stay apart, or turning around would make the lines
   jump */
static void refresh_f3(void *screen, const FrameSnapshot *snapshot, float scale) {
    char text[F3_LINES][F3_LINE_SIZE];
    format_timing(text[0], sizeof(text[0]), snapshot, 0);
    ui_cached_text_set(screen, &f3_lines[0], text[0]);
    f3_count = 1;
    if (!f3_lines_format(text)) {
        return;
    }
    if (f3_scale != scale || f3_width != max_width) {
        f3_scale = scale;
        f3_width = max_width;
        f3_split = 0;
    }
    for (unsigned i = 0; i < F3_LINES; i++) {
        UiCachedText *line = &f3_lines[f3_count++];
        if (i == F3_FACING && !f3_split) {
            char joined[F3_LINE_SIZE * 2];
            unsigned length = 0;
            joined[0] = 0;
            append(joined, sizeof(joined), &length, text[F3_FACING]);
            append(joined, sizeof(joined), &length, " ");
            append(joined, sizeof(joined), &length, text[F3_ANGLES]);
            ui_cached_text_set(screen, line, joined);
            if (ui_cached_text_width_scaled(screen, line, scale) <= max_width) {
                i = F3_ANGLES;
                continue;
            }
            f3_split = 1;
        }
        ui_cached_text_set(screen, line, text[i]);
    }
}

/* like Java, each line has its own background */
static void draw_f3(void *screen, const FrameSnapshot *snapshot) {
    static constexpr Color white = {1.0f, 1.0f, 1.0f, 1.0f};
    const float scale = static_cast<float>(profiler_settings_get(PROFILER_SCALE)) * 0.01f;
    if (f3_age++ % F3_REFRESH_FRAMES == 0) {
        refresh_f3(screen, snapshot, scale);
    }
    const Color background = {20.0f / 255.0f, 20.0f / 255.0f, 20.0f / 255.0f,
                              static_cast<float>(profiler_settings_get(PROFILER_OPACITY)) * 0.01f};
    const int corner = profiler_settings_get(PROFILER_CORNER);
    const int graph = profiler_settings_get(PROFILER_FRAME_GRAPH) != 0;
    /* whole pixels, so that all lines look the same */
    const int step = static_cast<int>(static_cast<float>(FONT_LINE_HEIGHT) * scale + 0.5f);
    const int height = static_cast<int>(f3_count) * step +
                       (graph ? static_cast<int>(static_cast<float>(GRAPH_HEIGHT) * scale) : 0);
    int y = (corner & 2) ? 238 - height : 1;
    for (unsigned i = 0; i < f3_count; i++, y += step) {
        const int width = ui_cached_text_width_scaled(screen, &f3_lines[i], scale);
        const int left = (corner & 1) ? max_width + 4 - width : 1;
        ui_fill(screen, left, y, left + width + 3, y + step, &background);
        ui_cached_text_draw_scaled(screen, &f3_lines[i], static_cast<float>(left + 1), static_cast<float>(y + 2), 1.0f,
                                   scale, &white);
    }
    if (graph) {
        const float width = static_cast<float>(GRAPH_WIDTH) * scale;
        draw_frame_graph((corner & 1) ? static_cast<float>(max_width) + 5.0f - width : 3.0f, static_cast<float>(y + 2),
                         scale);
    }
}

static bool over_unpaused_hud(void *game) {
    void *screen = hud;
    return game && screen &&
           (reinterpret_cast<void *(*)(void *)>(SEAM_MinecraftGame_getScreen))(game) == screen &&
           ui_ingame_hud_ready(screen);
}

/* SELECT while the chosen button is held turns F3 on, and again goes back to what was shown before. SELECT is hidden from the
   game until it is let go, or it would open a screen */
static void sample_buttons(void *input, unsigned controller) {
    reinterpret_cast<void (*)(void *, unsigned)>(SEAM_InputPlatform_sample)(input, controller);
    static constexpr u32 held[] = {0, BUTTON_DOWN, BUTTON_UP, BUTTON_L};
    constinit static u32 previous[CONTROLLERS]{};
    constinit static bool taken[CONTROLLERS]{};
    constinit static int before_f3{PROFILER_OVERLAY_OFF};
    if (controller >= CONTROLLERS) {
        return;
    }
    u32 &buttons = *reinterpret_cast<u32 *>(static_cast<u8 *>(input) + INPUT_BUTTONS);
    const bool pressed = (buttons & ~previous[controller] & BUTTON_SELECT) != 0;
    previous[controller] = buttons;
    if (!(buttons & BUTTON_SELECT)) {
        taken[controller] = false;
        return;
    }
    if (pressed && (buttons & held[profiler_settings_get(PROFILER_F3_BUTTONS)]) && over_unpaused_hud(s->host.minecraft_game)) {
        taken[controller] = true;
        if (controller == 0) {
            const int mode = profiler_settings_get(PROFILER_OVERLAY);
            if (mode != PROFILER_OVERLAY_F3) {
                before_f3 = mode;
            }
            profiler_settings_set(PROFILER_OVERLAY, mode == PROFILER_OVERLAY_F3 ? before_f3 : PROFILER_OVERLAY_F3);
        }
    }
    if (taken[controller]) {
        buttons &= ~static_cast<u32>(BUTTON_SELECT);
    }
}

/* only draw over the unpaused HUD */
static void render_overlay(void *game, int display) {
    int mode = profiler_settings_get(PROFILER_OVERLAY);
    void *screen = hud;
    if (mode == PROFILER_OVERLAY_OFF || profiler_settings_get(PROFILER_SCREEN) != display || !game || !screen ||
        (reinterpret_cast<void *(*)(void *)>(SEAM_MinecraftGame_getScreen))(game) != screen ||
        !ui_ingame_hud_ready(screen)) {
        return;
    }
    max_width = display == PROFILER_SCREEN_TOP ? TOP_MAX_WIDTH : BOTTOM_MAX_WIDTH;
    FrameSnapshot snapshot;
    u32 sequence;
    if (!read_published(&snapshot, &sequence)) {
        return;
    }
    if (mode == PROFILER_OVERLAY_FULL && snapshot.valid && state.read_sequence != sequence) {
        state.read_sequence = sequence;
        refresh_heaps();
    }
    if (mode == PROFILER_OVERLAY_F3) {
        draw_f3(screen, &snapshot);
        return;
    }
    draw_overlay(screen, mode, &snapshot);
}

/* FrameTimerDisplay::render runs every frame, with the bottom screen as its target */
static void on_frame_timer_render(void *, void *game) {
    render_overlay(game, PROFILER_SCREEN_BOTTOM);
}

void profiler_overlay_render_top(void *screen) {
    render_overlay(ui_screen_game(screen), PROFILER_SCREEN_TOP);
}

/* entry uses the native end-frame registers and stack, branch to
   the timer call with its arguments and flags intact */
[[gnu::naked]] static void on_frame_timer_gate() {
    __asm__ volatile("ldr pc, =%c0\n" : : "i"(SEAM_RenderDebugAndEndFrame_frameTimerCall));
}

[[gnu::pcs("aapcs-vfp")]] static void on_render_bottom(void *screen, int x, int y, float partial_tick) {
    (reinterpret_cast<RenderBottomFn>(bottom_hook.trampoline))(screen, x, y, partial_tick);
    hud = screen;
}

static void *on_hud_destroy(void *screen) {
    if (hud == screen) {
        hud = nullptr;
    }
    return (reinterpret_cast<void *(*)(void *)>(destroy_hook.trampoline))(screen);
}

int profiler_overlay_install() {
    int result = hook_manager_patch_call(SEAM_InputPlatform_sampleCall, 0xEB000CF6u,
                                         reinterpret_cast<u32>(sample_buttons));
    if (result) {
        return result;
    }
    result =
        hook_install_pair(&render_hook, SEAM_FrameTimerDisplay_render, on_frame_timer_render, 0xE92D4FF3u, 0xE1A06000u);
    if (result) {
        return result;
    }
    result = hook_install_pair(&gate_hook, SEAM_RenderDebugAndEndFrame_frameTimerGate, on_frame_timer_gate, 0xE3500000u,
                               0x0A000005u);
    if (result) {
        return result;
    }
    result = hook_install_layer_pair(&bottom_hook, SEAM_InGamePlayScreen_renderBottomScreen,
                                     reinterpret_cast<void *>(on_render_bottom), 0xE92D4FF0u, 0xE1A05000u);
    if (result) {
        return result;
    }
    result =
        hook_install_layer_pair(&destroy_hook, SEAM_HudScreen_destructor, on_hud_destroy, 0xE59F23D4u, 0xE92D41F0u);
    if (result) {
        return result;
    }
    return hook_install_layer_pair(&vblank_hook, SEAM_RenderDeviceCTR_onDisplayVblank, on_vblank, 0xE3500B01u,
                                   0x1A000016u);
}
