#pragma once

/* Finds the game addresses the refill needs by reading dirttown.exe's code, so a game update that only moves
   them does not need a new mod release. Reads only; never writes to the game. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    layout_queue_routine,  /* RVA of the pending-grain append routine */
    layout_grain_system,   /* site -> grain system */
    layout_grain_snapshot, /* grain system -> CPU grain snapshot vector (48-byte records) */
    layout_free_slots,     /* grain system -> free slot id vector (uint32) */
    layout_pending,        /* grain system -> pending grain request vector (48-byte records) */
    layout_container_poses,/* grain system -> container pose vector */
    layout_pose_stride,    /* bytes per container pose */
    layout_items
};

typedef enum { found_none, found_pattern, found_table } FoundBy;

typedef struct {
    uint32_t value[layout_items];
    FoundBy by[layout_items];
} GameLayout;

typedef void (*ScanTrace)(const char* fmt, ...);

/* The item's short name for logs, e.g. "queue". */
const char* layout_name(int item);

/* Scan a PE image as Windows maps it (headers at `image`, sections at their RVAs). `trace` may be NULL. Items not
   found are left found_none. Returns the number of items found. */
int scan_image(const uint8_t* image, size_t mapped_size, GameLayout* out, ScanTrace trace);

/* Today's values for a build the mod was tested on, or false. */
bool known_layout(const char* game_id, GameLayout* out);

enum { queue_prologue_size = 22 };

/* True when these bytes are the queue routine's prologue (the scan pattern). */
bool queue_prologue_matches(const uint8_t bytes[queue_prologue_size]);
