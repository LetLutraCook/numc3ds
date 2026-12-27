#include <3ds.h>
#include <atomic>
#include "memory_guard.h"
#include "../hook_manager.h"
#include "../settings/video_settings.h"
#include "../seams.h"
#include "../state.h"

/* Lowers the render distance one step at a time while the game's heaps are nearly full. When an allocation on another
   thread fails anyway, that thread waits for the memory instead of stopping the game. */

enum : u32 {
    HEAPS = 0x00A30D18, /* the two big heaps, filled in this order */
    HEAP_FREE_LIST = 0x3C,
    HEAP_MUTEX = 0x58,
    MUTEX_LOCK = 0x00123170,
    MUTEX_UNLOCK = 0x001231B0,
    PLAYER_CHUNK_RADIUS = 0x1BBC,
    ALLOC_FAILED = 0x00114A7C,
    LARGE_BLOCK = 0x10000,
    LOW_TOTAL = 5 << 20,
    LOW_BLOCK = 3 << 19,
    CHECK_FRAMES = 32,
    STEP_CHECKS = 6,
    MINIMUM = 2,
    MAX_NAPS = 400,
};

struct FreeBlock {
    u32 unknown0, size, unknown8;
    const FreeBlock *next;
};
static_assert(offsetof(FreeBlock, next) == 0xC);

extern "C" {
[[gnu::used]] constinit NuMC3DS_Hook memory_guard_hook{};
}
constinit static std::atomic<u32> main_thread{}, naps{};
constinit static u32 frames{}, hold{};

static void measure(u8 *heap, u32 *total, u32 *largest) {
    reinterpret_cast<void (*)(void *)>(MUTEX_LOCK)(heap + HEAP_MUTEX);
    for (auto *block = *reinterpret_cast<const FreeBlock **>(heap + HEAP_FREE_LIST); block; block = block->next) {
        if (block->size >= LARGE_BLOCK) {
            *total += block->size;
        }
        if (block->size > *largest) {
            *largest = block->size;
        }
    }
    reinterpret_cast<void (*)(void *)>(MUTEX_UNLOCK)(heap + HEAP_MUTEX);
}

void memory_guard_frame(void *player) {
    main_thread.store(reinterpret_cast<u32>(getThreadLocalStorage()), std::memory_order_relaxed);
    const bool urgent = naps.load(std::memory_order_relaxed) != 0;
    if (!player || !video_settings_get(VIDEO_MEMORY_GUARD)) {
        return;
    }
    const int distance = *reinterpret_cast<const int *>(static_cast<const u8 *>(player) + PLAYER_CHUNK_RADIUS);
    if (++frames % CHECK_FRAMES && !urgent) {
        return;
    }
    u32 total = 0, largest = 0;
    for (u32 i = 0; i < 2; i++) {
        measure(reinterpret_cast<u8 *const *>(HEAPS)[i], &total, &largest);
    }
    if (hold && !urgent) {
        hold--;
    } else if ((urgent || total < LOW_TOTAL || largest < LOW_BLOCK) && distance > static_cast<int>(MINIMUM)) {
        hold = STEP_CHECKS;
        const int next = distance - (urgent ? 2 : 1), minimum = MINIMUM;
        reinterpret_cast<void (*)(void *, int)>(SEAM_LocalPlayer_requestChunkRadius)(player, next < minimum ? minimum : next);
    }
    naps.store(0, std::memory_order_relaxed);
}

/* a failed request on any thread but the main one: nonzero to try it again */
extern "C" [[gnu::used]] int memory_guard_wait() {
    const u32 main = main_thread.load(std::memory_order_relaxed);
    if (!video_settings_get(VIDEO_MEMORY_GUARD) || !main || main == reinterpret_cast<u32>(getThreadLocalStorage()) ||
        naps.fetch_add(1, std::memory_order_relaxed) >= MAX_NAPS) {
        return 0;
    }
    svcSleepThread(20000000);
    return 1;
}

/* in the middle of Heap::alloc, right before it stops the game. r4 = heap choice, 2 once both heaps were tried */
[[gnu::naked]] static void alloc_failed() {
    asm("cmp r4, #2\n"
        "bne 1f\n"
        "bl memory_guard_wait\n"
        "cmp r0, #0\n"
        "movne r4, #1\n"
        "ldrne pc, =0x00114970\n"
        "1: ldr r1, =0x00A30D08\n"
        "ldr ip, =memory_guard_hook\n"
        "ldr pc, [ip, %0]\n"
        ".ltorg\n"
        :: "I"(offsetof(NuMC3DS_Hook, trampoline)));
}

int memory_guard_install() {
    return hook_install_pair(&memory_guard_hook, ALLOC_FAILED, alloc_failed, 0xE5910004u, 0xE3A02001u);
}
