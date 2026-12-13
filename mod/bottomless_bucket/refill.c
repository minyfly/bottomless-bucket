#include "refill.h"
#include "debug.h"
#include "grain.h"
#include "scan.h"
#include <math.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

enum {
    max_slots = 524288,
    max_bucket_grains = 8192,
    spill_template_count = 16, /* released grains sampled for spill direction and materials */
    max_batch_grains = 256,    /* hard cap for the "grains per batch" setting */
    min_holding_grains = 128,
    min_pour_loss = 16,
    holding_tolerance = 4,
    settle_ms = 400,
    sample_period_ms = 50,
    batch_period_ms = 33,
    raised_saturation_ms = 400,
    pocket_width = 64,
    pocket_height = 32,
    batch_log_interval = 16,
    max_hashed = 65536,
    max_containers = 16 /* the container number is 4 bits of the grain tag */
};

static const uint32_t container_tag = 0x84000000;

RefillOptions refill_options = {
    .developer = false,
    .batch_size = 256
};

/* Fixed since 0.6.0 at the values the player signed off in 0.4.0 (INI settings in 0.3.3-0.5.2). Loose grains
   inside the bucket always block a spot, placement is always bottom-up, and new grains always inherit the
   bucket's full rigid-body motion. */
static const float hole_size = 0.9f;   /* a spot must be this many grain spacings clear of every grain centre */
static const float eject_speed = 3.0f; /* developer diagnostics: speed relative to the bucket that counts as ejected */

typedef struct {
    uintptr_t begin;
    uintptr_t end;
    uintptr_t capacity;
} GrainVector;

typedef struct {
    uint32_t slot;
    bool left_free_list;
    float local[3];
    int container;
} Reservation;

typedef enum { queue_rejected, queue_tagged, queue_untagged } QueueResult;

typedef struct {
    size_t slot;
    Grain grain;
} BucketGrain;

typedef bool (*QueueGrain)(uintptr_t system, const float position[3],
                           const float velocity[3], uint32_t material);

static Grain snapshot[max_slots];
static BucketGrain held[max_bucket_grains];
static size_t held_count;
static size_t load_ceiling;
static bool wait_for_settled_load;
static int held_container = -1;
static uintptr_t held_machine;
static size_t settling_count;
static ULONGLONG settling_since;
static ULONGLONG next_sample;
static const char* waiting_reason;
static bool refill_started;
static bool refill_blocked;
static bool restored;
static bool lip_down;
static bool full_while_raised;
static bool have_poured;
static size_t batch_count;
static size_t total_queued;
static ULONGLONG next_batch;
static ULONGLONG saturated_since;
static Reservation reservations[max_bucket_grains];
static size_t reservation_count;
static bool queue_uncertain;
static uint32_t free_slot_ids[max_slots];
static bool free_slot_map[max_slots];
/* Grains near the bucket, bucketed by 0.1 m cell, so a candidate hole can be checked against real distances. */
static int32_t cell_head[pocket_width][pocket_height][pocket_width];
static int32_t hashed_next[max_hashed];
static float hashed_pos[max_hashed][3];
static size_t hashed_count;
static bool hash_overflow;
/* Highest grain in each 0.1 m column: a hole below it is inside the bed, not on top. */
static float column_top[pocket_width][pocket_width];
/* Lowest site of the settled scoop in each 0.1 m column: the bucket floor there. */
static float column_floor[pocket_width][pocket_width];
static size_t rejected_floating;
typedef struct {
    float score;
    uint32_t index;
} Candidate;
static Candidate candidates[max_bucket_grains];
static size_t rejected_filled;
static float placement_cover;
static float spacing_or_default(void);
static float pocket_origin[3];
static float fill_top;
static const Grain* spill_templates[spill_template_count];
static Grain deeper_placements[max_batch_grains];
static float placement_depth;
static float placement_height;
static float spill_z;
static float inward;
static float target_z;
static bool queued_slot[max_slots];
static BucketRegion region;
static float scoop_points[max_bucket_grains][3];
static float grain_spacing;
static float batch_gap_tagged;
static float batch_gap_loose;
static size_t batch_overlaps;
static float last_lip_drop;
static size_t last_bucket_count;
static size_t last_tagged_count;
static size_t last_queue_clamp;

/* The game fields outside the loader SDK, found at load by scan.c (or taken from its table for a tested build).
   Published once by refill_set_layout; read only after layout_ready. */
static GameLayout layout;
static volatile LONG layout_ready;
/* Data checks on the found fields, once per site, before the first native call (check_layout). */
static bool layout_checked;
/* The scan finished without every item. */
static bool layout_missing;
/* The "refill=skipped reason=<item>-not-found" line is logged once per load. */
static bool missing_logged;
static bool choice_logged; /* refill=bucket-choice, once per switch-on */
static uintptr_t learned_machine; /* the machine and container of the last locked load in this site */
static int learned_container = -1;

void refill_set_layout(const GameLayout* found) {
    layout = *found;
    InterlockedExchange(&layout_ready, 1);
}

static bool layout_complete(void) {
    if (!InterlockedCompareExchange(&layout_ready, 1, 1)) {
        return false;
    }
    for (int item = 0; item < layout_items; ++item) {
        if (layout.by[item] == found_none) {
            return false;
        }
    }
    return true;
}

static uintptr_t field(uintptr_t system, int item) {
    return system + layout.value[item];
}

static size_t pose_stride(void) {
    return layout.value[layout_pose_stride];
}

/* MachineName gives the instance name: the first large loader in a save is "large_loader", a second
   one bought later is "large_loader_2" (same class). Accept "large_loader" plus an optional "_<digits>",
   and nothing else, so "large_loader_2_bucket" and the like are never taken for the loader. */
bool refill_is_large_loader(const char* name) {
    static const char base[] = "large_loader";
    size_t length = sizeof base - 1;
    if (strncmp(name, base, length) != 0) {
        return false;
    }
    const char* rest = name + length;
    if (!*rest) {
        return true;
    }
    if (*rest++ != '_' || !*rest) {
        return false;
    }
    for (; *rest; ++rest) {
        if (*rest < '0' || *rest > '9') {
            return false;
        }
    }
    return true;
}

static bool read_game(uintptr_t address, void* destination, size_t size) {
    return ReadProcessMemory(GetCurrentProcess(), (const void*)address, destination, size, NULL);
}

static bool read_vector(uintptr_t address, GrainVector* vector, size_t stride) {
    return read_game(address, vector, sizeof *vector) &&
           vector->begin && vector->begin <= vector->end && vector->end <= vector->capacity &&
           (vector->end - vector->begin) % stride == 0;
}

static int container_of(const Grain* grain) {
    if (!grain->alive || (grain->tag & container_tag) != container_tag) {
        return -1;
    }
    return (grain->tag >> 16) & 15;
}

void reset_refill(void) {
    last_queue_clamp = 0;
    held_count = 0;
    load_ceiling = 0;
    wait_for_settled_load = false;
    held_container = -1;
    held_machine = 0;
    choice_logged = false;
    settling_count = 0;
    settling_since = 0;
    next_sample = 0;
    waiting_reason = NULL;
    refill_started = false;
    refill_blocked = false;
    restored = false;
    lip_down = false;
    full_while_raised = false;
    have_poured = false;
    inward = 0.0f;
    batch_count = 0;
    total_queued = 0;
    next_batch = 0;
    saturated_since = 0;
    placement_depth = 0;
    grain_spacing = 0.0f;
    batch_gap_tagged = INFINITY;
    batch_gap_loose = INFINITY;
    batch_overlaps = 0;
    last_lip_drop = 0.0f;
    last_bucket_count = 0;
    memset(&region, 0, sizeof region);
    debug_reset();
}

void reset_refill_site(void) {
    reset_refill();
    learned_machine = 0;
    learned_container = -1;
    reservation_count = 0;
    queue_uncertain = false;
    layout_checked = false;
    memset(queued_slot, 0, sizeof queued_slot);
}

static void report_wait(const MLApi* loader, const char* mod_id, const char* reason) {
    if (waiting_reason != reason) {
        waiting_reason = reason;
        if (refill_options.developer) {
            loader->Log(mod_id, "refill=waiting reason=%s", reason);
        }
    }
}

static QueueResult queue_replacement(QueueGrain queue_grain, uintptr_t system, const Grain* source) {
    GrainVector before;
    if (!read_vector(field(system, layout_pending), &before, sizeof(Grain)) ||
        before.capacity - before.end < sizeof(Grain) ||
        !queue_grain(system, source->world, source->velocity, source->material)) {
        return queue_rejected;
    }

    GrainVector after;
    if (!read_vector(field(system, layout_pending), &after, sizeof(Grain)) ||
        after.begin != before.begin || after.end - before.end != sizeof(Grain)) {
        return queue_untagged;
    }

    /* The game reserved the request. Add the stock grain's bucket-local position and tag. */
    return WriteProcessMemory(GetCurrentProcess(), (void*)(before.end + offsetof(Grain, local)),
                              (const unsigned char*)source + offsetof(Grain, local),
                              sizeof source->local + sizeof source->tag, NULL)
               ? queue_tagged : queue_untagged;
}

static bool find_batch_slots(uintptr_t system, uint32_t predicted_slots[max_batch_grains],
                             const GrainVector* pending, size_t ahead, size_t requested) {
    GrainVector free_slots;
    if (!read_vector(field(system, layout_free_slots), &free_slots, sizeof(uint32_t))) {
        return false;
    }
    size_t free_count = (free_slots.end - free_slots.begin) / sizeof(uint32_t);
    if (ahead > free_count || free_count - ahead < requested ||
        pending->capacity - pending->end < requested * sizeof(Grain)) {
        return false;
    }
    /* The stock step uses the free list from the end, in pending-request order. */
    uintptr_t start = free_slots.end - (ahead + requested) * sizeof(uint32_t);
    return read_game(start, predicted_slots, requested * sizeof(uint32_t));
}

static void reconcile_reservations(uintptr_t system, size_t slots) {
    if (!reservation_count) {
        return;
    }
    GrainVector free_slots;
    bool have_free = read_vector(field(system, layout_free_slots), &free_slots, sizeof(uint32_t));
    size_t bytes = have_free ? free_slots.end - free_slots.begin : 0;
    have_free = have_free && bytes <= sizeof free_slot_ids &&
                read_game(free_slots.begin, free_slot_ids, bytes);
    if (have_free) {
        memset(free_slot_map, 0, sizeof free_slot_map);
        for (size_t i = 0; i < bytes / sizeof(uint32_t); ++i) {
            uint32_t slot = free_slot_ids[i];
            if (slot < max_slots) {
                free_slot_map[slot] = true;
            }
        }
    }
    size_t remaining = 0;
    for (size_t i = 0; i < reservation_count; ++i) {
        Reservation request = reservations[i];
        if (request.slot < slots && snapshot[request.slot].alive) {
            continue;
        }
        if (have_free) {
            if (free_slot_map[request.slot] && request.left_free_list) {
                continue;
            }
            request.left_free_list |= !free_slot_map[request.slot];
        }
        reservations[remaining++] = request;
    }
    reservation_count = remaining;
}

static bool grain_has_position(const Grain* grain) {
    return isfinite(grain->world[0]) && isfinite(grain->world[1]) && isfinite(grain->world[2]) &&
           isfinite(grain->local[0]) && isfinite(grain->local[1]) && isfinite(grain->local[2]);
}

static void lock_ceiling(const MLApi* loader, const char* mod_id, uintptr_t machine,
                         int bucket, size_t bucket_count, size_t slots) {
    load_ceiling = bucket_count;
    held_machine = machine;
    held_container = bucket;
    learned_machine = machine;
    learned_container = bucket;
    for (size_t axis = 0; axis < 3; ++axis) {
        pocket_origin[axis] = INFINITY;
    }
    fill_top = -INFINITY;
    for (size_t axis = 0; axis < 3; ++axis) {
        region.min[axis] = INFINITY;
        region.max[axis] = -INFINITY;
    }
    size_t points = 0;
    for (size_t slot = 0; slot < slots; ++slot) {
        const Grain* grain = &snapshot[slot];
        if (container_of(grain) == bucket && grain_has_position(grain)) {
            for (size_t axis = 0; axis < 3; ++axis) {
                pocket_origin[axis] = fminf(pocket_origin[axis], grain->local[axis] - 0.1f);
                region.min[axis] = fminf(region.min[axis], grain->local[axis]);
                region.max[axis] = fmaxf(region.max[axis], grain->local[axis]);
            }
            fill_top = fmaxf(fill_top, grain->local[1]);
            if (points < max_bucket_grains) {
                memcpy(scoop_points[points++], grain->local, sizeof scoop_points[0]);
            }
        }
    }
    region.fill_top = fill_top;
    float spacing_p10 = 0.0f;
    grain_spacing = debug_spacing((const float (*)[3])scoop_points, points, &spacing_p10);
    /* A hole is a candidate site with no grain centre closer than hole_size x spacing. */
    if (refill_options.developer) {
        loader->Log(mod_id, "refill=ceiling-locked container=%d target=%zu fill_top_m=%.2f grains=%zu "
                    "nn_median_m=%.3f nn_p10_m=%.3f hole_m=%.3f",
                    bucket, load_ceiling, fill_top, points, grain_spacing, spacing_p10,
                    hole_size * spacing_or_default());
    }
}

/* The native step uploads this pose after shifting the origin into GPU coordinates. */
static bool read_pose(uintptr_t system, int bucket, ContainerPose* pose) {
    GrainVector poses;
    if (!read_vector(field(system, layout_container_poses), &poses, pose_stride()) ||
        (size_t)bucket >= (poses.end - poses.begin) / pose_stride() ||
        !read_game(poses.begin + (size_t)bucket * pose_stride(), pose, sizeof *pose)) {
        return false;
    }
    for (size_t i = 0; i < 3; ++i) {
        if (!isfinite(pose->origin[i]) || !isfinite(pose->linear[i]) || !isfinite(pose->angular[i])) {
            return false;
        }
        for (size_t j = 0; j <= i; ++j) {
            float dot = 0.0f;
            for (size_t k = 0; k < 3; ++k) {
                dot += pose->axes[i][k] * pose->axes[j][k];
            }
            if (!isfinite(dot) || fabsf(dot - (i == j ? 1.0f : 0.0f)) > 0.03f) {
                return false;
            }
        }
    }
    return true;
}

/* Which container is the driven loader's bucket, or -1. Haulers, crushers and tippers are containers too.
   1. Once a load has locked on this machine in this site, its container is the bucket from then on (learned).
      A loaded hauler can't confuse it, and an emptied bucket waits instead of a hauler being "refilled".
   2. Otherwise the only container holding at least min_holding_grains (stray grains don't count: the
      00:07 run on December 13 stalled on 4 grains left in a hauler).
   3. Otherwise wait, and log the counts once per switch-on (refill=bucket-choice).
   Position is not used: in that run PlayerPos returned 1 but (0,0,0), and the grain/pose frame is shifted
   from the game's world (bucket grains near (308, 37, 218) where the dump has (-119, 62, -517)). */
static int choose_bucket(const MLApi* loader, const char* mod_id, uintptr_t machine,
                         const size_t counts[max_containers], const double sums[max_containers][3]) {
    if (learned_machine && learned_machine == machine && learned_container >= 0) {
        return learned_container;
    }
    int loaded = 0;
    int only = -1;
    for (int container = 0; container < max_containers; ++container) {
        if (counts[container] >= min_holding_grains) {
            ++loaded;
            only = container;
        }
    }
    if (loaded <= 1) {
        return only;
    }
    if (!choice_logged) {
        choice_logged = true;
        char line[512];
        int used = snprintf(line, sizeof line, "refill=bucket-choice loaded=%d", loaded);
        for (int container = 0; container < max_containers && used > 0 && (size_t)used < sizeof line;
             ++container) {
            if (counts[container]) {
                double n = (double)counts[container];
                used += snprintf(line + used, sizeof line - used, " c%d=%zu at=%.1f,%.1f,%.1f", container,
                                 counts[container], sums[container][0] / n, sums[container][1] / n,
                                 sums[container][2] / n);
            }
        }
        loader->Log(mod_id, "%s pick=none", line);
    }
    return -1;
}

/* Before the first native call in a site: do the found fields hold what the refill expects? Returns the item
   that failed, or NULL. `snapshot` holds `slots` records read from the snapshot field. */
static const char* check_layout(uintptr_t system, size_t slots, int bucket) {
    /* Snapshot: 48-byte records (read_vector), `alive` only ever 0 or 1 (GPU buffer exports in evidence/), live
       grains at finite positions, and at least one live grain. */
    size_t alive = 0;
    for (size_t i = 0; i < slots; ++i) {
        const Grain* grain = &snapshot[i];
        if (grain->alive > 1 || (grain->alive && !(isfinite(grain->world[0]) && isfinite(grain->world[1]) &&
                                                  isfinite(grain->world[2]) && fabsf(grain->world[0]) < 1e6f &&
                                                  fabsf(grain->world[1]) < 1e6f && fabsf(grain->world[2]) < 1e6f))) {
            return "grain_snapshot";
        }
        alive += grain->alive;
    }
    if (!alive) {
        return "grain_snapshot";
    }
    /* Free slots: uint32 slot ids (below max_slots, as queue_batch requires); most of the ones the stock step takes
       next are not live. An id past the snapshot's end counts as not live, as in queue_batch. */
    GrainVector free_slots;
    uint32_t ids[256];
    if (!read_vector(field(system, layout_free_slots), &free_slots, sizeof(uint32_t))) {
        return "free_slots";
    }
    size_t free_count = (free_slots.end - free_slots.begin) / sizeof(uint32_t);
    size_t sample = free_count < 256 ? free_count : 256;
    if (free_count > max_slots ||
        (sample && !read_game(free_slots.end - sample * sizeof(uint32_t), ids, sample * sizeof(uint32_t)))) {
        return "free_slots";
    }
    size_t live = 0;
    for (size_t i = 0; i < sample; ++i) {
        if (ids[i] >= max_slots) {
            return "free_slots";
        }
        live += ids[i] < slots && snapshot[ids[i]].alive;
    }
    if (live * 2 > sample) {
        return "free_slots";
    }
    /* Pending requests: 48-byte records. */
    GrainVector pending;
    if (!read_vector(field(system, layout_pending), &pending, sizeof(Grain))) {
        return "pending";
    }
    /* Container poses: records of the found stride, and the bucket's has finite values and orthonormal axes. */
    ContainerPose pose;
    if (!read_pose(system, bucket, &pose)) {
        return "container_poses";
    }
    return NULL;
}

static void apply_pose(const ContainerPose* pose, Grain* grain) {
    float offset[3];
    for (size_t i = 0; i < 3; ++i) {
        offset[i] = pose->axes[0][i] * grain->local[0] +
                    pose->axes[1][i] * grain->local[1] +
                    pose->axes[2][i] * grain->local[2];
        grain->world[i] = pose->origin[i] + offset[i];
    }
    /* Rigid-body velocity at the replacement point, matching the stock predictor. */
    for (size_t i = 0; i < 3; ++i) {
        size_t j = (i + 1) % 3;
        size_t k = (i + 2) % 3;
        grain->velocity[i] = pose->linear[i] + pose->angular[j] * offset[k] - pose->angular[k] * offset[j];
    }
}

static bool pocket_cell(const float local[3], int cell[3]) {
    const int limits[3] = {pocket_width, pocket_height, pocket_width};
    for (size_t i = 0; i < 3; ++i) {
        float index = (local[i] - pocket_origin[i]) / 0.1f;
        if (!(index >= 0 && index < limits[i])) {
            return false;
        }
        cell[i] = (int)index;
    }
    return true;
}

static float spacing_or_default(void) {
    return grain_spacing > 0.0f ? grain_spacing : 0.1f;
}

static void hash_reset(void) {
    memset(cell_head, 0xff, sizeof cell_head);
    hashed_count = 0;
    hash_overflow = false;
    for (size_t x = 0; x < pocket_width; ++x) {
        for (size_t z = 0; z < pocket_width; ++z) {
            column_top[x][z] = -INFINITY;
        }
    }
}

static void hash_insert(const float local[3]) {
    int cell[3];
    if (!pocket_cell(local, cell)) {
        return;
    }
    column_top[cell[0]][cell[2]] = fmaxf(column_top[cell[0]][cell[2]], local[1]);
    if (hashed_count >= max_hashed) {
        hash_overflow = true;
        return;
    }
    int32_t index = (int32_t)hashed_count++;
    memcpy(hashed_pos[index], local, sizeof hashed_pos[index]);
    hashed_next[index] = cell_head[cell[0]][cell[1]][cell[2]];
    cell_head[cell[0]][cell[1]][cell[2]] = index;
}

/* True when no grain centre is within `gap` of the point: a hole one grain wide. */
static bool hole_open(const float local[3], float gap) {
    int cell[3];
    if (hash_overflow || !pocket_cell(local, cell)) {
        return false;
    }
    int r = (int)ceilf(gap / 0.1f);
    for (int x = cell[0] - r; x <= cell[0] + r; ++x) {
        for (int y = cell[1] - r; y <= cell[1] + r; ++y) {
            for (int z = cell[2] - r; z <= cell[2] + r; ++z) {
                if (x < 0 || y < 0 || z < 0 || x >= pocket_width || y >= pocket_height || z >= pocket_width) {
                    continue;
                }
                for (int32_t i = cell_head[x][y][z]; i >= 0; i = hashed_next[i]) {
                    float dx = hashed_pos[i][0] - local[0];
                    float dy = hashed_pos[i][1] - local[1];
                    float dz = hashed_pos[i][2] - local[2];
                    if (dx * dx + dy * dy + dz * dz < gap * gap) {
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

/* How much gravel sits above the point in its column (m). Positive means the hole is inside the bed. */
static float cover_above(const float local[3]) {
    int cell[3];
    if (!pocket_cell(local, cell)) {
        return -INFINITY;
    }
    return column_top[cell[0]][cell[2]] - local[1];
}

/* True when the point rests on the bucket floor or on a grain directly below it, so it is not floating. */
static bool supported_below(const float local[3], float spacing) {
    int cell[3];
    if (!pocket_cell(local, cell)) {
        return false;
    }
    if (local[1] <= column_floor[cell[0]][cell[2]] + 0.5f * spacing) {
        return true;
    }
    float reach = 0.75f * spacing;
    for (int x = cell[0] - 1; x <= cell[0] + 1; ++x) {
        for (int y = cell[1] - 2; y <= cell[1]; ++y) {
            for (int z = cell[2] - 1; z <= cell[2] + 1; ++z) {
                if (x < 0 || y < 0 || z < 0 || x >= pocket_width || y >= pocket_height || z >= pocket_width) {
                    continue;
                }
                for (int32_t i = cell_head[x][y][z]; i >= 0; i = hashed_next[i]) {
                    float dy = local[1] - hashed_pos[i][1];
                    float dx = hashed_pos[i][0] - local[0];
                    float dz = hashed_pos[i][2] - local[2];
                    if (dy >= 0.5f * spacing && dy <= 1.3f * spacing && dx * dx + dz * dz < reach * reach) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

static int compare_candidates(const void* a, const void* b) {
    float x = ((const Candidate*)a)->score, y = ((const Candidate*)b)->score;
    return (x > y) - (x < y);
}

static bool find_spill_direction(void) {
    float released_mean = 0.0f;
    for (size_t i = 0; i < spill_template_count; ++i) {
        released_mean += spill_templates[i]->local[2];
    }
    released_mean /= spill_template_count;

    float mean_z = 0.0f;
    float min_z = INFINITY;
    float max_z = -INFINITY;
    size_t anchors = 0;
    for (size_t i = 0; i < held_count; ++i) {
        const Grain* grain = &held[i].grain;
        if (grain_has_position(grain)) {
            mean_z += grain->local[2];
            min_z = fminf(min_z, grain->local[2]);
            max_z = fmaxf(max_z, grain->local[2]);
            ++anchors;
        }
    }
    if (!anchors) {
        return false;
    }
    mean_z /= (float)anchors;
    spill_z = released_mean;
    inward = mean_z >= spill_z ? 1.0f : -1.0f;
    float back = inward > 0 ? max_z : min_z;
    target_z = mean_z + 0.35f * (back - mean_z);
    return true;
}

static size_t choose_deeper_placements(size_t slots, int bucket, const ContainerPose* pose, size_t requested) {
    hash_reset();
    debug_gaps_begin();
    for (size_t i = 0; i < slots; ++i) {
        const Grain* grain = &snapshot[i];
        if (!grain->alive) {
            continue;
        }
        if (container_of(grain) == bucket) {
            hash_insert(grain->local);
            debug_add_nearby(grain->local, true);
            continue;
        }
        /* Loose grains carry no bucket-local position, so derive it from the pose. When the bucket tips the game
           drops the bucket tag from the whole load, so during a pour nearly every grain in the bed is loose. */
        float local[3];
        int cell[3];
        world_to_local(pose, grain->world, local);
        if (!pocket_cell(local, cell)) {
            continue;
        }
        debug_add_nearby(local, false);
        hash_insert(local);
    }
    for (size_t i = 0; i < reservation_count; ++i) {
        if (reservations[i].container == bucket) {
            hash_insert(reservations[i].local);
        }
    }

    /* Candidates are the grain sites of the settled scoop, deepest first and then toward the back. */
    size_t candidate_count = 0;
    for (size_t x = 0; x < pocket_width; ++x) {
        for (size_t z = 0; z < pocket_width; ++z) {
            column_floor[x][z] = INFINITY;
        }
    }
    for (size_t j = 0; j < held_count; ++j) {
        const Grain* anchor = &held[j].grain;
        int cell[3];
        if (grain_has_position(anchor) && pocket_cell(anchor->local, cell)) {
            column_floor[cell[0]][cell[2]] = fminf(column_floor[cell[0]][cell[2]], anchor->local[1]);
        }
    }
    for (size_t j = 0; j < held_count; ++j) {
        const Grain* anchor = &held[j].grain;
        float depth = (anchor->local[2] - spill_z) * inward;
        int cell[3];
        if (!grain_has_position(anchor) || depth < 0.18f || anchor->local[1] > fill_top ||
            !pocket_cell(anchor->local, cell)) {
            continue;
        }
        candidates[candidate_count++] = (Candidate){
            .score = 3.0f * anchor->local[1] + fabsf(anchor->local[2] - target_z), .index = (uint32_t)j};
    }
    qsort(candidates, candidate_count, sizeof *candidates, compare_candidates);

    float spacing = spacing_or_default();
    float gap = hole_size * spacing;
    placement_depth = 0.0f;
    placement_height = 0.0f;
    placement_cover = 0.0f;
    rejected_filled = 0;
    rejected_floating = 0;
    size_t count = 0;
    for (size_t c = 0; c < candidate_count && count < requested; ++c) {
        const Grain* best = &held[candidates[c].index].grain;
        if (!hole_open(best->local, gap)) {
            ++rejected_filled;
            continue;
        }
        float cover = cover_above(best->local);
        /* A hole with at least half a grain of gravel above is inside the bed. Otherwise the spot is allowed
           when it rests on the floor or a grain below: deepest-first order then fills an emptied bucket from
           the floor up, and nothing appears floating above the pile. */
        if (cover < 0.5f * spacing && !supported_below(best->local, spacing)) {
            ++rejected_floating;
            continue;
        }
        deeper_placements[count] = *best;
        deeper_placements[count].material = spill_templates[count % spill_template_count]->material;
        apply_pose(pose, &deeper_placements[count]);
        hash_insert(best->local);
        placement_depth += (best->local[2] - spill_z) * inward;
        placement_height += best->local[1];
        placement_cover += isfinite(cover) ? cover : 0.0f;
        ++count;
    }
    if (count) {
        placement_depth /= (float)count;
        placement_height /= (float)count;
        placement_cover /= (float)count;
        float placed[max_batch_grains][3];
        for (size_t i = 0; i < count; ++i) {
            memcpy(placed[i], deeper_placements[i].local, sizeof placed[i]);
        }
        debug_measure_gaps((const float (*)[3])placed, count, grain_spacing,
                           &batch_gap_tagged, &batch_gap_loose, &batch_overlaps);
    }
    return count;
}

/* Follow recent replacements and the stock grains from the scoop, and log a refill=physics line each second. */
static void observe_physics(const MLApi* loader, const char* mod_id, uintptr_t system, size_t slots,
                            uint32_t checksum, ULONGLONG now) {
    debug_snapshot_sample(checksum);
    ContainerPose pose;
    if (!read_pose(system, held_container, &pose)) {
        return;
    }
    debug_observe(snapshot, slots, &pose, &region, held_container, eject_speed, now);
    for (size_t i = 0; i < held_count; ++i) {
        size_t slot = held[i].slot;
        if (slot >= slots || queued_slot[slot]) {
            continue;
        }
        const Grain* grain = &snapshot[slot];
        if (grain->alive && grain->material == held[i].grain.material && container_of(grain) != held_container) {
            debug_observe_stock(i, grain, &pose, &region, eject_speed);
        }
    }
    char line[512];
    if (debug_physics_line(now, line, sizeof line)) {
        loader->Log(mod_id, "refill=physics %s", line);
    }
}

RefillStatus refill_status(size_t* count, size_t* target) {
    *count = 0;
    *target = load_ceiling;
    if (layout_missing || refill_blocked || queue_uncertain) {
        return status_unavailable;
    }
    if (waiting_reason && (!strcmp(waiting_reason, "large-loader-not-controlled") ||
                           !strcmp(waiting_reason, "different-loader-toggle-to-set-new-ceiling"))) {
        return status_wrong_machine;
    }
    if (refill_started) {
        *count = last_bucket_count;
        return full_while_raised ? status_full : status_refilling;
    }
    if (held_count) {
        *count = held_count;
        return status_ready;
    }
    return settling_since ? status_settling : status_needs_load;
}

/* Developer card: the raw numbers, shown instead of the player card in developer mode. */
void show_dev_card(const MLApi* loader, const char* key) {
    static char state[128];
    static char hint[128];
    if (!load_ceiling || !refill_started) {
        snprintf(state, sizeof state, "%s", waiting_reason ? waiting_reason
                                            : held_count ? "armed, tip to pour" : "waiting for bucket");
    } else {
        snprintf(state, sizeof state, "lip %.2f  %zu/%zu  batch %zu", last_lip_drop, last_bucket_count,
                 load_ceiling, batch_count);
    }
    debug_card_hint(hint, sizeof hint);
    MLCard card = {.title = "Bottomless Bucket (dev)", .state = state, .hint = hint};
    if (key && key[0]) {
        card.keys = 1;
        card.key[0] = key;
        card.what[0] = "Turn off";
    }
    loader->Card(&card);
}

static size_t batch_size(void) {
    int size = refill_options.batch_size;
    return size < 1 ? 1 : size > max_batch_grains ? max_batch_grains : (size_t)size;
}

/* Grains physically in the bucket: the game's tagged count plus untagged live grains inside the scoop's box.
   With the bucket curled far back the game leaves new grains untagged (0.3.6 run: the tagged count stayed 0
   for about 10 s while 16-grain batches kept going in and spilled over), so tags alone let the refill overflow. */
static size_t physical_count(size_t slots, int bucket, const ContainerPose* pose, size_t tagged) {
    const float margin = 0.15f;
    size_t count = tagged;
    for (size_t i = 0; i < slots; ++i) {
        const Grain* grain = &snapshot[i];
        if (!grain->alive || container_of(grain) == bucket) {
            continue;
        }
        float local[3];
        world_to_local(pose, grain->world, local);
        if (local[0] >= region.min[0] - margin && local[0] <= region.max[0] + margin &&
            local[2] >= region.min[2] - margin && local[2] <= region.max[2] + margin &&
            local[1] >= region.min[1] - margin && local[1] <= region.fill_top + 0.5f) {
            ++count;
        }
    }
    return count;
}

static void queue_batch(const MLApi* loader, const char* mod_id, uintptr_t system,
                        size_t slots, size_t tagged_count, ULONGLONG now) {
    ContainerPose pose;
    if (!read_pose(system, held_container, &pose)) {
        report_wait(loader, mod_id, "bucket-pose-unavailable");
        return;
    }
    size_t bucket_count = physical_count(slots, held_container, &pose, tagged_count);
    last_tagged_count = tagged_count;
    /* The back is above the lip during a pour. Use hysteresis around level. */
    float lip_drop = inward * pose.axes[2][1];
    last_lip_drop = lip_drop;
    last_bucket_count = bucket_count;
    lip_down = lip_drop >= (lip_down ? 0.05f : 0.17f);
    have_poured |= lip_down;
    if (lip_down) {
        full_while_raised = false;
        saturated_since = 0;
    } else if (full_while_raised || !have_poured) {
        report_wait(loader, mod_id, full_while_raised ? "full-until-next-tip" : "waiting-for-pour-angle");
        return;
    }
    if (bucket_count >= load_ceiling) {
        if (!lip_down && !reservation_count) {
            full_while_raised = true;
            restored = true;
            loader->Log(mod_id, "refill=full container=%d bucket_grains=%zu target=%zu batches=%zu",
                        held_container, bucket_count, load_ceiling, batch_count);
        }
        return;
    }
    if (bucket_count + reservation_count >= load_ceiling) {
        saturated_since = 0;
        report_wait(loader, mod_id, "load-ceiling-including-unresolved");
        return;
    }

    GrainVector pending;
    if (!read_vector(field(system, layout_pending), &pending, sizeof(Grain))) {
        report_wait(loader, mod_id, "native-grain-queue-has-no-room");
        return;
    }
    /* Unresolved entries can overlap native pending work. Count both conservatively. */
    size_t pending_count = (pending.end - pending.begin) / sizeof(Grain);
    size_t room = load_ceiling - bucket_count - reservation_count;
    size_t batch = batch_size();
    if (pending_count >= room || (lip_down && room - pending_count < batch)) {
        saturated_since = 0;
        report_wait(loader, mod_id, "load-ceiling-including-native-queue");
        return;
    }
    room -= pending_count;
    size_t requested = room < batch ? room : batch;
    /* Never ask for more than the native queue has room for: find_batch_slots refuses a whole batch that
       does not fit, and the mod must not make the game grow (reallocate) its queue. */
    size_t queue_room = (pending.capacity - pending.end) / sizeof(Grain);
    if (requested > queue_room) {
        requested = queue_room;
        last_queue_clamp = queue_room;
    }
    if (!requested) {
        report_wait(loader, mod_id, "native-grain-queue-full");
        return;
    }
    size_t clear = choose_deeper_placements(slots, held_container, &pose, requested);
    /* Deep holes are scarce, so a pour takes whatever it finds rather than waiting for a full batch. */
    if (!clear) {
        if (!lip_down && !reservation_count && !pending_count) {
            if (!saturated_since) {
                saturated_since = now;
            } else if (now - saturated_since >= raised_saturation_ms) {
                full_while_raised = true;
                restored = true;
                loader->Log(mod_id, "refill=placement-saturated container=%d bucket_grains=%zu target=%zu",
                            held_container, bucket_count, load_ceiling);
            }
        } else {
            saturated_since = 0;
        }
        report_wait(loader, mod_id, rejected_floating ? "only-floating-spots-open" : "no-open-spots");
        return;
    }
    saturated_since = 0;
    requested = clear;
    uint32_t predicted_slots[max_batch_grains];
    if (!find_batch_slots(system, predicted_slots, &pending, pending_count, requested)) {
        report_wait(loader, mod_id, "native-grain-queue-has-no-room");
        return;
    }
    for (size_t i = 0; i < requested; ++i) {
        uint32_t slot = predicted_slots[i];
        if (slot >= max_slots || (slot < slots && snapshot[slot].alive)) {
            report_wait(loader, mod_id, "predicted-slot-not-inactive");
            return;
        }
        for (size_t j = 0; j < i; ++j) {
            if (slot == predicted_slots[j]) {
                report_wait(loader, mod_id, "duplicate-predicted-slot");
                return;
            }
        }
        for (size_t j = 0; j < reservation_count; ++j) {
            if (slot == reservations[j].slot) {
                report_wait(loader, mod_id, "predicted-slot-still-unresolved");
                return;
            }
        }
    }
    QueueGrain queue_grain = (QueueGrain)((uintptr_t)loader->game + layout.value[layout_queue_routine]);
    size_t accepted = 0;
    while (accepted < requested) {
        uint32_t predicted_slot = predicted_slots[requested - 1 - accepted];
        const Grain* placement = &deeper_placements[accepted];
        QueueResult result = queue_replacement(queue_grain, system, placement);
        if (result == queue_rejected) {
            break;
        }
        Reservation* request = &reservations[reservation_count++];
        *request = (Reservation){.slot = predicted_slot, .container = held_container};
        memcpy(request->local, placement->local, sizeof request->local);
        if (result == queue_untagged) {
            ++accepted;
            queue_uncertain = true;
            loader->Log(mod_id, "refill=blocked reason=accepted-request-could-not-be-tagged slot=%u",
                        predicted_slot);
            break;
        }
        queued_slot[predicted_slot] = true;
        debug_track(predicted_slot, placement->material, now);
        ++accepted;
    }
    if (!accepted) {
        report_wait(loader, mod_id, "native-grain-queue-refused-batch");
        return;
    }

    total_queued += accepted;
    ++batch_count;
    waiting_reason = NULL;
    if (refill_options.developer && (batch_count == 1 || restored || batch_count % batch_log_interval == 0)) {
        loader->Log(mod_id, "refill=batch batch=%zu%s target=%zu before_refill=%zu tagged=%zu accepted=%zu/%zu "
                    "total_queued=%zu unresolved_after=%zu native_pending_before=%zu lip_drop=%.2f "
                    "mean_depth_from_spill_m=%.2f mean_local_height_m=%.2f mean_cover_m=%.2f rejected_filled=%zu "
                    "rejected_floating=%zu min_gap_tagged_m=%.3f min_gap_loose_m=%.3f overlaps=%zu "
                    "queue_clamped_to=%zu",
                    batch_count, restored ? " resumed" : "", load_ceiling, bucket_count, tagged_count, accepted,
                    requested, total_queued, reservation_count, pending_count, lip_drop, placement_depth,
                    placement_height, placement_cover, rejected_filled, rejected_floating,
                    isfinite(batch_gap_tagged) ? batch_gap_tagged : -1.0f,
                    isfinite(batch_gap_loose) ? batch_gap_loose : -1.0f, batch_overlaps, last_queue_clamp);
    }
    restored = false;
}

void update_refill(const MLApi* loader, uintptr_t site, const char* mod_id) {
    /* 0.5.2: no game-ID gate. Refill runs on any build whose scan finds every item and whose data checks pass
       (queue prologue, check_layout); otherwise only the refill turns off. */
    if (refill_blocked || queue_uncertain) {
        return;
    }
    if (!layout_complete()) {
        layout_missing = InterlockedCompareExchange(&layout_ready, 1, 1) != 0;
        if (layout_missing && !missing_logged) {
            missing_logged = true;
            int item = 0;
            while (item < layout_items && layout.by[item] != found_none) {
                ++item;
            }
            loader->Log(mod_id, "refill=skipped reason=%s-not-found", layout_name(item));
        }
        report_wait(loader, mod_id, layout_missing ? "game-addresses-not-found" : "address-scan-running");
        return;
    }
    ULONGLONG now = GetTickCount64();
    if (now < next_sample) {
        return;
    }
    next_sample = held_count ? now : now + sample_period_ms;

    uintptr_t system = field(site, layout_grain_system);
    uintptr_t machine = loader->Controlled(site);
    char name[64] = "";
    if (machine) {
        loader->MachineName(machine, name, sizeof name);
    }
    if (!refill_is_large_loader(name)) {
        report_wait(loader, mod_id, "large-loader-not-controlled");
        return;
    }
    if (held_machine && held_machine != machine) {
        report_wait(loader, mod_id, "different-loader-toggle-to-set-new-ceiling");
        return;
    }

    GrainVector grains;
    if (!read_vector(field(system, layout_grain_snapshot), &grains, sizeof(Grain))) {
        report_wait(loader, mod_id, "grain-snapshot-vector-unavailable");
        return;
    }
    size_t bytes = grains.end - grains.begin;
    if (!bytes || bytes > sizeof snapshot || !read_game(grains.begin, snapshot, bytes)) {
        report_wait(loader, mod_id, "grain-snapshot-empty-or-unreadable");
        return;
    }
    size_t slots = bytes / sizeof(Grain);
    reconcile_reservations(system, slots);
    size_t counts[max_containers] = {0};
    double sums[max_containers][3] = {{0}};
    for (size_t slot = 0; slot < slots; ++slot) {
        int container = container_of(&snapshot[slot]);
        if (container >= 0) {
            ++counts[container];
            for (int i = 0; i < 3; ++i) {
                sums[container][i] += snapshot[slot].world[i];
            }
        }
    }
    /* Haulers, crushers and tippers are containers too, so gravel left in one must not hide the bucket
       (0.6.0 and earlier stalled on "multiple-filled-containers" after a pour into a hauler). Once a load
       is locked the bucket is known; before that, choose_bucket. */
    int bucket = load_ceiling ? held_container : choose_bucket(loader, mod_id, machine, counts, sums);
    size_t bucket_count = bucket >= 0 ? counts[bucket] : 0;
    if (bucket < 0) {
        wait_for_settled_load = true;
        settling_since = 0;
    }
    if (bucket < 0 || bucket_count > max_bucket_grains) {
        report_wait(loader, mod_id, bucket < 0 ? "no-loaded-bucket" : "bucket-load-too-large");
        return;
    }
    uint32_t checksum = 2166136261u;
    for (size_t slot = 0; refill_started && refill_options.developer && slot < slots; ++slot) {
        if (container_of(&snapshot[slot]) == bucket) {
            /* Fold bucket grain positions so the physics line can tell a repeated readback from a fresh one. */
            uint32_t bits[3];
            memcpy(bits, snapshot[slot].world, sizeof bits);
            checksum = (checksum ^ bits[0] ^ (bits[1] << 7) ^ (bits[2] >> 3)) * 16777619u;
        }
    }
    if (refill_started) {
        /* Ejection tracking only feeds the developer card and refill=physics lines. */
        if (refill_options.developer) {
            observe_physics(loader, mod_id, system, slots, checksum, now);
        }
        if (now >= next_batch) {
            next_batch = now + batch_period_ms;
            queue_batch(loader, mod_id, system, slots, bucket_count, now);
        }
        return;
    }
    /* The target is locked only once a load has settled (below). Locking on the key press caught a bucket
       mid-scoop: a 0.3.4 run locked target=25 and then refused to refill a settled 5,058-grain load. */
    if (held_count && bucket_count > held_count + holding_tolerance) {
        held_count = 0;
        settling_since = 0;
        /* More gravel arrived before the first pour: re-lock the target to the bigger load once it settles. */
        load_ceiling = 0;
        debug_reset_stock();
    }
    if (!held_count) {
        if (bucket_count < min_holding_grains) {
            settling_since = 0;
            report_wait(loader, mod_id, "load-too-small-to-arm");
            return;
        }
        if (!settling_since || bucket != held_container || bucket_count > settling_count + holding_tolerance ||
            settling_count > bucket_count + holding_tolerance) {
            settling_count = bucket_count;
            settling_since = now;
            held_container = bucket;
            report_wait(loader, mod_id, "load-settling");
            return;
        }
        if (now - settling_since < settle_ms) {
            return;
        }
        if (!load_ceiling) {
            lock_ceiling(loader, mod_id, machine, bucket, bucket_count, slots);
        }
        for (size_t slot = 0; slot < slots; ++slot) {
            if (container_of(&snapshot[slot]) == bucket) {
                held[held_count++] = (BucketGrain){slot, snapshot[slot]};
            }
        }
        next_sample = now;
        waiting_reason = NULL;
        loader->Log(mod_id, "refill=armed container=%d bucket_grains=%zu target=%zu", bucket, held_count, load_ceiling);
        return;
    }
    if (bucket_count + min_pour_loss > held_count) {
        return;
    }

    size_t requested = 0;
    for (size_t i = 0; i < held_count && requested < spill_template_count; ++i) {
        const BucketGrain* original = &held[i];
        int current_container = original->slot < slots ? container_of(&snapshot[original->slot]) : -1;
        if (current_container < 0 && original->grain.material < 16 && grain_has_position(&original->grain)) {
            spill_templates[requested++] = &original->grain;
        }
    }
    if (requested < spill_template_count || !find_spill_direction()) {
        return;
    }

    uintptr_t entry = (uintptr_t)loader->game + layout.value[layout_queue_routine];
    uint8_t signature[queue_prologue_size];
    if (!loader->game || !read_game(entry, signature, sizeof signature) || !queue_prologue_matches(signature)) {
        refill_blocked = true;
        loader->Log(mod_id, "refill=skipped reason=queue-signature-mismatch");
        return;
    }
    if (!layout_checked) {
        const char* failed = check_layout(system, slots, held_container);
        if (failed) {
            refill_blocked = true;
            loader->Log(mod_id, "refill=skipped reason=%s-check-failed", failed);
            return;
        }
        layout_checked = true;
        loader->Log(mod_id, "refill=checks ok grain_slots=%zu", slots);
    }
    refill_started = true;
    next_batch = now + batch_period_ms;
    queue_batch(loader, mod_id, system, slots, bucket_count, now);
}

ModeChange mode_step(bool* wanted, bool* running, bool driving, bool pressed) {
    if (pressed) {
        if (!driving) {
            return mode_needs_loader;
        }
        *wanted = !*wanted;
        *running = *wanted;
        return *wanted ? mode_switched_on : mode_switched_off;
    }
    bool should_run = *wanted && driving;
    if (should_run == *running) {
        return mode_unchanged;
    }
    *running = should_run;
    return should_run ? mode_resumed : mode_paused;
}
