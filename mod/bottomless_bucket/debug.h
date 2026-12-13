#pragma once

/* Ejection diagnostics: grain spacing, placement gaps, and how replacement grains move after they spawn. */
#include "grain.h"
#include <stdbool.h>
#include <windows.h>

/* Bucket-local box of the settled scoop. A grain outside it has left the bucket. */
typedef struct {
    float min[3];
    float max[3];
    float fill_top;
} BucketRegion;

typedef enum { motion_left = -1, motion_normal = 0, motion_ejected = 1 } Motion;

/* Nearest-neighbour spacing of a settled load (median, and 10th percentile in *p10). 0 when too few points. */
float debug_spacing(const float (*points)[3], size_t count, float* p10);

/* Per-batch gaps: collect grains near the bucket, then measure each placement against them. */
void debug_gaps_begin(void);
void debug_add_nearby(const float local[3], bool tagged);
void debug_measure_gaps(const float (*placements)[3], size_t count, float spacing,
                        float* gap_tagged, float* gap_loose, size_t* overlaps);

Motion debug_classify(const Grain* grain, const ContainerPose* pose, const BucketRegion* region,
                      float eject_speed, float* rel_speed, float* up_speed);

void debug_reset(void);
void debug_reset_stock(void);
void debug_track(uint32_t slot, uint32_t material, ULONGLONG now);
void debug_observe(const Grain* snapshot, size_t slots, const ContainerPose* pose, const BucketRegion* region,
                   int bucket, float eject_speed, ULONGLONG now);
void debug_observe_stock(size_t index, const Grain* grain, const ContainerPose* pose, const BucketRegion* region,
                         float eject_speed);
void debug_snapshot_sample(uint32_t checksum);

/* Once per second: writes the refill=physics fields into out and starts a new period. False if not due. */
bool debug_physics_line(ULONGLONG now, char* out, size_t size);
/* The short hint line for the HUD card. */
void debug_card_hint(char* out, size_t size);
