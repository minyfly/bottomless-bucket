#include "debug.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    max_nearby = 65536,
    spacing_samples = 512,
    track_capacity = 2048,
    max_stock = 8192,
    track_window_ms = 500,
    period_ms = 1000
};

/* A grain is "above the bed" when its centre is this far over the saved fill height. */
static const float above_bed_m = 0.15f;
/* Upward speed relative to the bucket that counts as spray once above the bed. */
static const float spray_up_speed = 1.0f;
/* Margin around the scoop's box before a grain counts as having left the bucket. */
static const float region_margin_m = 0.15f;

typedef struct {
    float local[3];
    bool tagged;
} Nearby;

typedef struct {
    uint32_t slot;
    uint32_t material;
    ULONGLONG queued_at;
    bool seen;
    bool tagged;
    bool ejected;
    bool done;
} Tracked;

typedef struct {
    size_t spawned;        /* replacements seen alive in the grain snapshot */
    size_t finished;       /* replacements whose 500 ms window ended */
    size_t finished_tagged;/* ...that the game tagged to the bucket at least once */
    size_t ejected;
    float max_rel;
    float max_up;
    double initial_sum;
    size_t initial_count;
    double bucket_speed_sum;
    size_t bucket_speed_count;
    size_t stock_moving;   /* stock grains from the scoop seen loose inside the bucket */
    size_t stock_ejected;
    float stock_max_rel;
    size_t samples;
    size_t fresh_samples;  /* samples whose bucket grains differed from the previous sample */
    float min_gap;
    size_t overlaps;
    size_t placements;
} Period;

static Nearby nearby[max_nearby];
static size_t nearby_count;
static float spacing_scratch[spacing_samples];
static Tracked tracked[track_capacity];
static size_t track_next;
static bool stock_seen[max_stock];
static bool stock_ejected[max_stock];
static Period period;
static Period last;
static ULONGLONG period_start;
static uint32_t last_checksum;
static float last_gap = INFINITY;

static float distance(const float a[3], const float b[3]) {
    float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return sqrtf(dx * dx + dy * dy + dz * dz);
}

static int compare_float(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;
    return (x > y) - (x < y);
}

static void clear_period(void) {
    memset(&period, 0, sizeof period);
    period.min_gap = INFINITY;
}

float debug_spacing(const float (*points)[3], size_t count, float* p10) {
    *p10 = 0.0f;
    if (count < 2) {
        return 0.0f;
    }
    size_t stride = count > spacing_samples ? count / spacing_samples : 1;
    size_t n = 0;
    for (size_t i = 0; i < count && n < spacing_samples; i += stride) {
        float best = INFINITY;
        for (size_t j = 0; j < count; ++j) {
            if (j != i) {
                float d = distance(points[i], points[j]);
                /* Identical points are duplicates, not neighbours. */
                if (d > 1e-4f && d < best) {
                    best = d;
                }
            }
        }
        if (isfinite(best)) {
            spacing_scratch[n++] = best;
        }
    }
    if (!n) {
        return 0.0f;
    }
    qsort(spacing_scratch, n, sizeof *spacing_scratch, compare_float);
    *p10 = spacing_scratch[n / 10];
    return spacing_scratch[n / 2];
}

void debug_gaps_begin(void) {
    nearby_count = 0;
}

void debug_add_nearby(const float local[3], bool tagged) {
    if (nearby_count < max_nearby) {
        Nearby* entry = &nearby[nearby_count++];
        memcpy(entry->local, local, sizeof entry->local);
        entry->tagged = tagged;
    }
}

void debug_measure_gaps(const float (*placements)[3], size_t count, float spacing,
                        float* gap_tagged, float* gap_loose, size_t* overlaps) {
    float overlap_below = spacing > 0.0f ? 0.75f * spacing : 0.075f;
    *gap_tagged = INFINITY;
    *gap_loose = INFINITY;
    *overlaps = 0;
    for (size_t p = 0; p < count; ++p) {
        float nearest = INFINITY;
        for (size_t i = 0; i < nearby_count; ++i) {
            float d = distance(placements[p], nearby[i].local);
            float* gap = nearby[i].tagged ? gap_tagged : gap_loose;
            if (d < *gap) {
                *gap = d;
            }
            if (d < nearest) {
                nearest = d;
            }
        }
        *overlaps += nearest < overlap_below;
    }
    float gap = fminf(*gap_tagged, *gap_loose);
    last_gap = gap;
    period.min_gap = fminf(period.min_gap, gap);
    period.overlaps += *overlaps;
    period.placements += count;
}

Motion debug_classify(const Grain* grain, const ContainerPose* pose, const BucketRegion* region,
                      float eject_speed, float* rel_speed, float* up_speed) {
    float local[3];
    float carried[3];
    world_to_local(pose, grain->world, local);
    bucket_velocity_at(pose, grain->world, carried);
    float rel[3] = {grain->velocity[0] - carried[0], grain->velocity[1] - carried[1],
                    grain->velocity[2] - carried[2]};
    *rel_speed = sqrtf(rel[0] * rel[0] + rel[1] * rel[1] + rel[2] * rel[2]);
    /* World y is up. */
    *up_speed = rel[1];
    if (local[0] < region->min[0] - region_margin_m || local[0] > region->max[0] + region_margin_m ||
        local[2] < region->min[2] - region_margin_m || local[2] > region->max[2] + region_margin_m ||
        local[1] < region->min[1] - region_margin_m) {
        return motion_left;
    }
    if (*rel_speed > eject_speed || (local[1] > region->fill_top + above_bed_m && *up_speed > spray_up_speed)) {
        return motion_ejected;
    }
    return motion_normal;
}

void debug_reset(void) {
    memset(tracked, 0, sizeof tracked);
    track_next = 0;
    clear_period();
    memset(&last, 0, sizeof last);
    last.min_gap = INFINITY;
    period_start = 0;
    last_gap = INFINITY;
    debug_reset_stock();
}

void debug_reset_stock(void) {
    memset(stock_seen, 0, sizeof stock_seen);
    memset(stock_ejected, 0, sizeof stock_ejected);
}

void debug_track(uint32_t slot, uint32_t material, ULONGLONG now) {
    Tracked* entry = &tracked[track_next];
    /* Overwriting an unfinished entry still counts it, so the totals stay honest. */
    if (entry->queued_at && !entry->done) {
        ++period.finished;
        period.finished_tagged += entry->tagged;
    }
    *entry = (Tracked){.slot = slot, .material = material, .queued_at = now};
    track_next = (track_next + 1) % track_capacity;
}

void debug_observe(const Grain* snapshot, size_t slots, const ContainerPose* pose, const BucketRegion* region,
                   int bucket, float eject_speed, ULONGLONG now) {
    float carried[3];
    bucket_velocity_at(pose, pose->origin, carried);
    period.bucket_speed_sum += sqrtf(carried[0] * carried[0] + carried[1] * carried[1] + carried[2] * carried[2]);
    ++period.bucket_speed_count;

    for (size_t i = 0; i < track_capacity; ++i) {
        Tracked* entry = &tracked[i];
        if (!entry->queued_at || entry->done) {
            continue;
        }
        if (now - entry->queued_at > track_window_ms) {
            entry->done = true;
            ++period.finished;
            period.finished_tagged += entry->tagged;
            continue;
        }
        const Grain* grain = entry->slot < slots ? &snapshot[entry->slot] : NULL;
        if (!grain || !grain->alive || grain->material != entry->material) {
            continue;
        }
        float rel, up;
        Motion motion = debug_classify(grain, pose, region, eject_speed, &rel, &up);
        if (!entry->seen) {
            entry->seen = true;
            ++period.spawned;
            period.initial_sum += rel;
            ++period.initial_count;
        }
        if ((grain->tag & 0x84000000u) == 0x84000000u && (int)((grain->tag >> 16) & 15) == bucket) {
            entry->tagged = true;
        }
        if (motion == motion_left) {
            /* Gone over the lip: the pour carried it away. Stop following it. */
            entry->done = true;
            ++period.finished;
            period.finished_tagged += entry->tagged;
            continue;
        }
        period.max_rel = fmaxf(period.max_rel, rel);
        period.max_up = fmaxf(period.max_up, up);
        if (motion == motion_ejected && !entry->ejected) {
            entry->ejected = true;
            ++period.ejected;
        }
    }
}

void debug_observe_stock(size_t index, const Grain* grain, const ContainerPose* pose, const BucketRegion* region,
                         float eject_speed) {
    if (index >= max_stock) {
        return;
    }
    float rel, up;
    Motion motion = debug_classify(grain, pose, region, eject_speed, &rel, &up);
    if (motion == motion_left) {
        return;
    }
    if (!stock_seen[index]) {
        stock_seen[index] = true;
        ++period.stock_moving;
    }
    period.stock_max_rel = fmaxf(period.stock_max_rel, rel);
    if (motion == motion_ejected && !stock_ejected[index]) {
        stock_ejected[index] = true;
        ++period.stock_ejected;
    }
}

void debug_snapshot_sample(uint32_t checksum) {
    ++period.samples;
    period.fresh_samples += checksum != last_checksum;
    last_checksum = checksum;
}

bool debug_physics_line(ULONGLONG now, char* out, size_t size) {
    if (!period_start) {
        period_start = now;
        return false;
    }
    if (now - period_start < period_ms) {
        return false;
    }
    float initial = period.initial_count ? (float)(period.initial_sum / (double)period.initial_count) : 0.0f;
    float bucket_speed = period.bucket_speed_count
                             ? (float)(period.bucket_speed_sum / (double)period.bucket_speed_count) : 0.0f;
    snprintf(out, size,
             "spawned=%zu finished=%zu finished_in_bucket=%zu ejected=%zu max_rel_speed=%.2f max_up_speed=%.2f "
             "mean_initial_rel_speed=%.2f bucket_speed=%.2f stock_loose=%zu stock_ejected=%zu "
             "stock_max_rel_speed=%.2f min_gap_m=%.3f overlaps=%zu/%zu snapshot_fresh=%zu/%zu",
             period.spawned, period.finished, period.finished_tagged, period.ejected, period.max_rel, period.max_up,
             initial, bucket_speed, period.stock_moving, period.stock_ejected, period.stock_max_rel,
             isfinite(period.min_gap) ? period.min_gap : -1.0f, period.overlaps, period.placements,
             period.fresh_samples, period.samples);
    last = period;
    clear_period();
    period_start = now;
    return true;
}

void debug_card_hint(char* out, size_t size) {
    if (!isfinite(last_gap)) {
        snprintf(out, size, "eject %zu/%zu  stock %zu/%zu  max %.1fm/s", last.ejected, last.spawned,
                 last.stock_ejected, last.stock_moving, last.max_rel);
        return;
    }
    snprintf(out, size, "gap %.2fm  eject %zu/%zu  stock %zu/%zu  max %.1fm/s", last_gap, last.ejected,
             last.spawned, last.stock_ejected, last.stock_moving, last.max_rel);
}
