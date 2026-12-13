#pragma once

/* Game grain and bucket-pose records as seen on Dirt Town 0.2.0, game ID 5c25db8fe242. Outside the loader SDK.
   Field offsets come from scan.c at load; the 48-byte record size is confirmed there by the scan. */
#include <stddef.h>
#include <stdint.h>

typedef struct {
    float world[3];
    uint32_t material;
    float velocity[3];
    uint32_t alive;
    float local[3];
    uint32_t tag;
} Grain;

typedef struct {
    float origin[4];
    float axes[3][4];
    float linear[4];
    float angular[4];
} ContainerPose;

_Static_assert(sizeof(Grain) == 48, "Game grain record is 48 bytes");
_Static_assert(offsetof(Grain, local) == 32, "Local position begins at byte 32");

/* World position = origin + sum(axes[j] * local[j]); the axes are orthonormal, so the inverse is a transpose. */
static inline void world_to_local(const ContainerPose* pose, const float world[3], float local[3]) {
    float d[3] = {world[0] - pose->origin[0], world[1] - pose->origin[1], world[2] - pose->origin[2]};
    for (int j = 0; j < 3; ++j) {
        local[j] = pose->axes[j][0] * d[0] + pose->axes[j][1] * d[1] + pose->axes[j][2] * d[2];
    }
}

/* Rigid-body velocity of the bucket at a world point: linear + angular x offset. */
static inline void bucket_velocity_at(const ContainerPose* pose, const float world[3], float out[3]) {
    float offset[3] = {world[0] - pose->origin[0], world[1] - pose->origin[1], world[2] - pose->origin[2]};
    for (int i = 0; i < 3; ++i) {
        int j = (i + 1) % 3;
        int k = (i + 2) % 3;
        out[i] = pose->linear[i] + pose->angular[j] * offset[k] - pose->angular[k] * offset[j];
    }
}
