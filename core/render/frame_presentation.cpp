#include <atomic>
#include "frame_presentation.h"
#include "../hook_manager.h"
#include "../seams.h"
#include "../runtime/memory_guard.h"
#include "../runtime/system_tick.h"
#include "../settings/video_settings.h"
#include "../state.h"
#include "../../diagnostics/graphics_stall.h"
#include <3ds.h>

/* each finished frame asks the GX thread for a swap, top vblank shows the latest request. frames running the
   20hz tick take over a refresh, so shorter ones after can finish in the same refresh, newer replaces older and the
   next refresh repeats the image. if that's about to happen and the next frame will probably miss, hold the new one
   and swap next vblank. otherwise native swap.
   with a frame rate limit a frame starts, and is shown, a fixed number of refreshes after the one before */

enum : u32 {
    DEVICE_TOP_BUFFERS = 0x16C,
    DEVICE_BOTTOM_BUFFERS = 0x178,
    DEVICE_DISPLAY_STATES = 0x184,
    DEVICE_RENDER_TARGET_STATES = 0x187,
    DEVICE_RENDER_TARGET = 0x18C,
    DEVICE_COMPLETING_RENDER_TARGET = 0x190,
    DEVICE_COMPLETING_DISPLAY = 0x194,
    DISPLAY_SLOTS = 3,
    RENDER_TARGETS = 2,
    TOP_DISPLAY = 0x400,
    BOTTOM_DISPLAY = 0x401,
    DISPLAY_WIDTH = 0xF0,
    DISPLAY_FORMAT_RGB8 = 0x8051,
    FRAME_HISTORY = 8,
    /* ARM11 ticks per 59.83 Hz refresh */
    REFRESH_TICKS = 4481134u,
    LONGEST_FRAME_SAMPLE = 2 * REFRESH_TICKS,
    /* stop waiting if the screen stops refreshing */
    LONGEST_LIMIT_WAIT = 8 * REFRESH_TICKS,
};

/* display slot states, the native vblank handler promotes ready slots and frees shown ones; submitFrame treats any
   nonzero state as in use, held is this module's state for a completed frame whose swap is not requested yet */
enum : u8 {
    SLOT_FREE = 0,
    SLOT_READY = 2,
    SLOT_HELD = 3,
};

using FrameFn = void (*)(u32, u32, u32, u32);
using SubmitFn = void (*)(u8 *);
using CompleteFn = void (*)(int);
using VblankFn = void (*)(unsigned);
using SwapFn = void (*)(u32, u32, u32, u32, u32);

constinit static NuMC3DS_Hook frame_hook{}, submit_hook{}, complete_hook{}, vblank_hook{};
constinit static NuMC3DS_Hook display_wait_hook{};

/* written by the main thread and read by the GX thread, Sequences number frames from 1 */
constinit static std::atomic<u32> frame_sequence{}, frame_start{}, submit_sequence{};
constinit static std::atomic<u32> target_sequence[RENDER_TARGETS]{};
constinit static std::atomic<u32> frame_ticks[FRAME_HISTORY]{};

/* counted by the GX thread */
constinit static std::atomic<u32> refreshes{};

/* main thread only */
constinit static u32 frame_refresh{};

/* GX thread only */
constinit static u32 last_vblank{}, next_show{};

static u32 now_ticks() {
    return static_cast<u32>(system_tick());
}

static u8 *active_device() {
    return *reinterpret_cast<u8 *const volatile *>(SEAM_DisplayContext_instance);
}

static u32 device_word(const u8 *device, u32 offset) {
    return *reinterpret_cast<const u32 *>(device + offset);
}

static void wait_for_display_slot(const u8 *device) {
    const volatile u8 *slots = device + DEVICE_DISPLAY_STATES;
    if (!slots[0] || !slots[1] || !slots[2]) {
        return;
    }
    const auto wait = graphics_stall_begin_display_wait();
    while (slots[0] && slots[1] && slots[2]) {
        graphics_stall_check_display(wait);
        // only reached when all three display buffers are occupied, let the GX thread release one
        svcSleepThread(100000);
    }
}

[[gnu::naked]] static void display_wait() {
    __asm__ volatile(
        "push {r0-r3, r12, lr}\n"
        "vpush {d0-d7}\n"
        "mov r0, r4\n"
        "ldr r12, =%c0\n"
        "blx r12\n"
        "vpop {d0-d7}\n"
        "pop {r0-r3, r12, lr}\n"
        "ldrb r0, [r4, #0x184]\n"
        "cmp r0, #0\n"
        "ldr pc, =%c1\n"
        :
        : "i"(wait_for_display_slot), "i"(SEAM_DisplayContext_displaySlotTest));
}

/* how many refreshes each frame lasts at least */
static u32 refreshes_per_frame() {
    static constexpr u32 lengths[] = {3, 2, 1};
    return lengths[video_settings_get(VIDEO_MAX_FRAMERATE)];
}

/* menus and loading stay as fast as they can */
static void wait_for_turn() {
    const u32 length = refreshes_per_frame();
    if (length > 1 && reinterpret_cast<void *(*)(void *)>(SEAM_Player_getPlayer)(s->host.minecraft_game)) {
        const u32 start = now_ticks();
        while (refreshes.load(std::memory_order_relaxed) - frame_refresh < length &&
               now_ticks() - start < LONGEST_LIMIT_WAIT) {
            svcSleepThread(500000);
        }
    }
    frame_refresh = refreshes.load(std::memory_order_relaxed);
}

static void frame(u32 a, u32 b, u32 c, u32 d) {
    void *const game = s->host.minecraft_game;
    memory_guard_frame(game ? reinterpret_cast<void *(*)(void *)>(SEAM_Player_getPlayer)(game) : nullptr);
    wait_for_turn();
    const u32 now = now_ticks();
    const u32 sequence = frame_sequence.load(std::memory_order_relaxed);
    if (sequence) {
        const u32 ticks = now - frame_start.load(std::memory_order_relaxed);
        frame_ticks[sequence % FRAME_HISTORY].store(ticks < LONGEST_FRAME_SAMPLE ? ticks : LONGEST_FRAME_SAMPLE,
                                                    std::memory_order_relaxed);
    }
    frame_start.store(now, std::memory_order_relaxed);
    frame_sequence.store(sequence + 1, std::memory_order_release);
    reinterpret_cast<FrameFn>(frame_hook.trampoline)(a, b, c, d);
}

/* records which frame owns the render target before submitFrame kicks it */
static void submit(u8 *device) {
    const u32 sequence = frame_sequence.load(std::memory_order_relaxed);
    target_sequence[device_word(device, DEVICE_RENDER_TARGET) % RENDER_TARGETS].store(sequence,
                                                                                      std::memory_order_relaxed);
    submit_sequence.store(sequence, std::memory_order_release);
    reinterpret_cast<SubmitFn>(submit_hook.trampoline)(device);
}

static u32 longest_recent_frame() {
    u32 longest = 0;
    for (const auto &ticks : frame_ticks) {
        const u32 value = ticks.load(std::memory_order_relaxed);
        longest = value > longest ? value : longest;
    }
    return longest;
}

static int other_frame_waiting(const u8 *device, u32 completing) {
    for (u32 slot = 0; slot < DISPLAY_SLOTS; slot++) {
        if (slot != completing && device[DEVICE_DISPLAY_STATES + slot] == SLOT_READY) {
            return 1;
        }
    }
    return 0;
}

/* Predicts whether the frame after the completing one finishes after the refresh following the next vblank, using
   the longest of the recent frame intervals */
static int next_frame_misses_following_refresh(const u8 *device) {
    const u32 completed = target_sequence[device_word(device, DEVICE_COMPLETING_RENDER_TARGET) % RENDER_TARGETS].load(
        std::memory_order_relaxed);
    if (!completed || !last_vblank || submit_sequence.load(std::memory_order_acquire) != completed) {
        return 0;
    }
    const u32 longest = longest_recent_frame();
    if (!longest) {
        return 0;
    }
    const u32 now = now_ticks();
    const u32 next_start =
        frame_sequence.load(std::memory_order_acquire) != completed ? frame_start.load(std::memory_order_relaxed) : now;
    const u32 next_vblank = last_vblank + ((now - last_vblank) / REFRESH_TICKS + 1) * REFRESH_TICKS;
    return static_cast<s32>(next_start + longest - (next_vblank + REFRESH_TICKS)) > 0;
}

/* a frame requested now is shown at the next refresh */
static int shown_too_early() {
    return refreshes_per_frame() > 1 && static_cast<s32>(refreshes.load(std::memory_order_relaxed) + 1 - next_show) < 0;
}

static void showing() {
    next_show = refreshes.load(std::memory_order_relaxed) + 1 + refreshes_per_frame();
}

/* GX thread, a newer completion supersedes a held frame whose swap was never requested */
static void complete(int count) {
    u8 *device = active_device();
    if (device) {
        for (u32 slot = 0; slot < DISPLAY_SLOTS; slot++) {
            if (device[DEVICE_DISPLAY_STATES + slot] == SLOT_HELD) {
                device[DEVICE_DISPLAY_STATES + slot] = SLOT_FREE;
            }
        }
        const u32 completing = device_word(device, DEVICE_COMPLETING_DISPLAY);
        if (completing < DISPLAY_SLOTS &&
            (shown_too_early() ||
             (other_frame_waiting(device, completing) && next_frame_misses_following_refresh(device)))) {
            device[DEVICE_RENDER_TARGET_STATES + device_word(device, DEVICE_COMPLETING_RENDER_TARGET)] = 0;
            device[DEVICE_DISPLAY_STATES + completing] = SLOT_HELD;
            return;
        }
    }
    showing();
    reinterpret_cast<CompleteFn>(complete_hook.trampoline)(count);
}

/* GX thread, after the native handler shows the waiting frame, request the held frame for the next refresh */
static void vblank(unsigned display) {
    reinterpret_cast<VblankFn>(vblank_hook.trampoline)(display);
    if (display != TOP_DISPLAY) {
        return;
    }
    last_vblank = now_ticks();
    refreshes.store(refreshes.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    u8 *device = active_device();
    if (!device || shown_too_early()) {
        return;
    }
    for (u32 slot = 0; slot < DISPLAY_SLOTS; slot++) {
        if (device[DEVICE_DISPLAY_STATES + slot] != SLOT_HELD) {
            continue;
        }
        const auto swap = reinterpret_cast<SwapFn>(SEAM_QueueSdkDisplayBufferSwap);
        swap(TOP_DISPLAY, device_word(device, DEVICE_TOP_BUFFERS + slot * 4), 0, DISPLAY_WIDTH, DISPLAY_FORMAT_RGB8);
        swap(BOTTOM_DISPLAY, device_word(device, DEVICE_BOTTOM_BUFFERS + slot * 4), 0, DISPLAY_WIDTH,
             DISPLAY_FORMAT_RGB8);
        device[DEVICE_DISPLAY_STATES + slot] = SLOT_READY;
        showing();
        return;
    }
}

/* the vblank release installs before the completion hold so a hold can never be left without its release */
int frame_presentation_install() {
    int result = hook_install_layer_pair(&display_wait_hook, SEAM_DisplayContext_waitForDisplaySlot, display_wait,
                                         0xE5D40184u, 0xE3500000u);
    if (result) {
        return result;
    }
    result =
        hook_install_layer_pair(&vblank_hook, SEAM_RenderDeviceCTR_onDisplayVblank, vblank, 0xE3500B01u, 0x1A000016u);
    if (result) {
        return result;
    }
    result = hook_install_layer_pair(&frame_hook, SEAM_RenderFrameAndDispatchClients, frame, 0xE92D4FF0u, 0xE1A04000u);
    if (result) {
        return result;
    }
    result = hook_install_layer_pair(&submit_hook, SEAM_DisplayContext_submitFrame, submit, 0xE92D47F0u, 0xE1A04000u);
    if (result) {
        return result;
    }
    return hook_install_layer_pair(&complete_hook, SEAM_RenderDeviceCTR_onCommandListComplete, complete, 0xE92D4038u,
                                   0xE3A01000u);
}
