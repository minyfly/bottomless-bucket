#include <assert.h>
#include <stdarg.h>
#include <stdio.h>
#include "../mod/bottomless_bucket/refill.h"

static ULONGLONG tick = 1000;
static ULONGLONG test_tick(void) { return tick; }
#define GetTickCount64 test_tick
#include "../mod/bottomless_bucket/refill.c"
#include "../mod/bottomless_bucket/debug.c"
#include "../mod/bottomless_bucket/pad.c"
#include "../mod/bottomless_bucket/scan.c"
#include "../mod/bottomless_bucket/settings_cleanup.c"
#undef GetTickCount64

/* Tidies a copy of text and checks the result and what was reported. */
static void check_tidy(const char* text, const char* expect, int rows, const char* names, int notes,
                       const char* note_names) {
    char out[8192];
    size_t kept = 0;
    TidyReport report;
    assert(settings_tidy(text, strlen(text), out, sizeof out - 1, &kept, &report));
    out[kept] = '\0';
    if (strcmp(out, expect) || report.dropped != rows || strcmp(report.dropped_names, names) ||
        report.refreshed != notes || strcmp(report.refreshed_names, note_names)) {
        printf("tidy mismatch:\n---got---\n%s\n---want---\n%s\n---dropped %d--- %s\n---refreshed %d--- %s\n", out,
               expect, report.dropped, report.dropped_names, report.refreshed, report.refreshed_names);
        assert(0);
    }
}

/* The help table in settings_cleanup.c must match mod.toml's [[setting]] list, name for name and word for word. */
static void check_help_matches_manifest(void) {
    FILE* file = fopen("mod/bottomless_bucket/mod.toml", "rb");
    if (!file) {
        file = fopen("../mod/bottomless_bucket/mod.toml", "rb");
    }
    assert(file && "run from the project folder or tests/");
    char line[1024], name[128] = "";
    size_t seen = 0;
    while (fgets(line, sizeof line, file)) {
        char value[1024];
        if (sscanf(line, "name = \"%127[^\"]\"", name) == 1) {
            continue;
        }
        if (sscanf(line, "help = \"%1023[^\"]\"", value) == 1) {
            assert(seen < current_setting_count);
            if (strcmp(current_settings[seen].name, name) || strcmp(current_settings[seen].help, value)) {
                printf("settings_cleanup.c differs from mod.toml at \"%s\":\n  code: %s\n  toml: %s\n", name,
                       current_settings[seen].help, value);
                assert(0);
            }
            assert(!settings_is_retired(name, strlen(name)));
            ++seen;
        }
    }
    fclose(file);
    assert(seen == current_setting_count);
}

/* The simulated site uses build 5c25db8fe242's layout (checked against scan.c's table in main). */
enum {
    site_grain_system = 0x4a70,
    grain_snapshot_vector = 0x4c8,
    free_slot_vector = 0x2f8,
    pending_grain_vector = 0x310,
    container_pose_vector = 0x5c8,
    container_pose_stride = 0x560,
    queue_grain_rva = 0x12dc740
};

enum { load_size = 256, grain_slots = 512, queue_capacity = 128 };
static unsigned char site_memory[site_grain_system + container_pose_vector + sizeof(GrainVector)];
static unsigned char poses[2][container_pose_stride];
static Grain grains[grain_slots], pending[queue_capacity];
static uint32_t free_ids[grain_slots - load_size];
static size_t native_accepted;
static uintptr_t machine = 1;

static uintptr_t control(uintptr_t site) { assert(site == (uintptr_t)site_memory); return machine; }
static int name(uintptr_t controlled, char* out, int size) {
    return snprintf(out, size, "%s", controlled ? "large_loader" : "");
}
static double driver[3] = {12, 20, 30}; /* the driven loader, 2 m from the bucket pose below */
static int where(uintptr_t site, double xyz[3]) {
    assert(site == (uintptr_t)site_memory);
    memcpy(xyz, driver, sizeof driver);
    return 1;
}
static char last_log[1024], last_skipped[1024];
static int skipped_logs;
static void info(const char* mod, const char* fmt, ...) {
    assert(mod && fmt);
    va_list args;
    va_start(args, fmt);
    vsnprintf(last_log, sizeof last_log, fmt, args);
    va_end(args);
    if (!strncmp(last_log, "refill=skipped", 14)) {
        ++skipped_logs;
        memcpy(last_skipped, last_log, sizeof last_skipped);
    }
}
static void toast(const char* message) { assert(message); }

static void write_vector(uintptr_t address, void* begin, void* end, void* capacity) {
    GrainVector vector = {(uintptr_t)begin, (uintptr_t)end, (uintptr_t)capacity};
    memcpy((void*)address, &vector, sizeof vector);
}

static bool append(uintptr_t system, const float position[3], const float velocity[3], uint32_t material) {
    GrainVector vector;
    assert(read_vector(system + pending_grain_vector, &vector, sizeof(Grain)));
    assert(vector.end < vector.capacity && material == 1);
    Grain request = {.material = material, .alive = 1};
    memcpy(request.world, position, sizeof request.world);
    memcpy(request.velocity, velocity, sizeof request.velocity);
    memcpy((void*)vector.end, &request, sizeof request);
    write_vector(system + pending_grain_vector, pending,
                 (void*)(vector.end + sizeof request), pending + queue_capacity);
    ++native_accepted;
    return true;
}

static void consume(uintptr_t system) {
    GrainVector queue, free;
    assert(read_vector(system + pending_grain_vector, &queue, sizeof(Grain)));
    assert(read_vector(system + free_slot_vector, &free, sizeof(uint32_t)));
    size_t free_count = (free.end - free.begin) / sizeof(uint32_t);
    size_t queued = (queue.end - queue.begin) / sizeof(Grain);
    for (size_t i = 0; i < queued; ++i) {
        assert(free_count);
        grains[free_ids[--free_count]] = pending[i];
    }
    write_vector(system + free_slot_vector, free_ids, free_ids + free_count, free_ids + (grain_slots - load_size));
    write_vector(system + pending_grain_vector, pending, pending, pending + queue_capacity);
}

static bool close_to(float a, float b) { return fabsf(a - b) < 0.001f; }

/* A grain that has poured out: untagged and well below the bucket, so the physical count no longer sees it.
   Its bucket-local position is kept, as the game's snapshot keeps the last one. */
static void pour_out(Grain* grain) {
    grain->tag = 0;
    grain->world[1] -= 50.0f;
}

int main(void) {
    /* A second loader bought in a save is "large_loader_2" (class large_loader). */
    assert(refill_is_large_loader("large_loader"));
    assert(refill_is_large_loader("large_loader_2"));
    assert(refill_is_large_loader("large_loader_13"));
    assert(!refill_is_large_loader("large_loader_"));
    assert(!refill_is_large_loader("large_loader_bucket"));
    assert(!refill_is_large_loader("large_loader_2_bucket"));
    assert(!refill_is_large_loader("large_loaderx"));
    assert(!refill_is_large_loader("walker"));
    assert(!refill_is_large_loader(""));
    const uintptr_t site = (uintptr_t)site_memory;
    const uintptr_t system = site + site_grain_system;
    const MLApi api = {.Controlled = control, .PlayerPos = where, .MachineName = name, .Toast = toast, .Log = info,
                       .game_id = "5c25db8fe242", .game = (uint8_t*)((uintptr_t)append - queue_grain_rva)};
    const ContainerPose pose = {.origin = {10, 20, 30},
                                .axes = {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}},
                                .linear = {2, 3, 4}, .angular = {1, 0, 0}};
    const ContainerPose raised = {.origin = {10, 20, 30},
                                  .axes = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}};
    memcpy(poses[1], &pose, sizeof pose);
    write_vector(system + container_pose_vector, poses, poses + 2, poses + 2);
    write_vector(system + grain_snapshot_vector, grains, grains + grain_slots, grains + grain_slots);
    write_vector(system + pending_grain_vector, pending, pending, pending + queue_capacity);
    for (uint32_t i = load_size; i < grain_slots; ++i) {
        free_ids[i - load_size] = i;
    }
    write_vector(system + free_slot_vector, free_ids, free_ids + (grain_slots - load_size),
                 free_ids + (grain_slots - load_size));

    refill_options.batch_size = 16; /* the original sequence below was written for 16-grain batches */
    reset_refill_site();
    /* Until the load-time scan publishes the addresses, refill only waits. */
    update_refill(&api, site, "test");
    assert(!strcmp(waiting_reason, "address-scan-running") && !held_count && !settling_since);
    GameLayout tested;
    assert(known_layout("5c25db8fe242", &tested) && !known_layout("4b79ec0bbdee", &tested) &&
           known_layout("5c25db8fe242", &tested));
    assert(tested.value[layout_grain_system] == site_grain_system &&
           tested.value[layout_grain_snapshot] == grain_snapshot_vector &&
           tested.value[layout_free_slots] == free_slot_vector &&
           tested.value[layout_pending] == pending_grain_vector &&
           tested.value[layout_container_poses] == container_pose_vector &&
           tested.value[layout_pose_stride] == container_pose_stride &&
           tested.value[layout_queue_routine] == queue_grain_rva);
    refill_set_layout(&tested);
    waiting_reason = NULL;
    tick += sample_period_ms;
    update_refill(&api, site, "test");
    assert(wait_for_settled_load && load_ceiling == 0);
    grains[0] = (Grain){.material = 1, .alive = 1, .tag = 0x8401ff00};
    tick += sample_period_ms;
    update_refill(&api, site, "test");
    assert(load_ceiling == 0);
    for (size_t i = 0; i < load_size; ++i) {
        grains[i] = (Grain){.material = 1, .alive = 1, .tag = 0x8401ff00,
                            .local = {(i % 16) * 0.15f, i < 16 ? 0.8f : 0.1f, (i / 16) * 0.12f}};
        apply_pose(&pose, &grains[i]);
    }
    tick += sample_period_ms;
    update_refill(&api, site, "test");
    tick += settle_ms;
    update_refill(&api, site, "test");
    assert(load_ceiling == load_size && held_count == load_size);

    /* Data checks on the found fields pass on a good site and name the field that is wrong. */
    assert(check_layout(system, grain_slots, 1) == NULL);
    snapshot[7].alive = 2;
    assert(!strcmp(check_layout(system, grain_slots, 1), "grain_snapshot"));
    snapshot[7].alive = 1;
    snapshot[7].world[1] = NAN;
    assert(!strcmp(check_layout(system, grain_slots, 1), "grain_snapshot"));
    snapshot[7] = grains[7];
    free_ids[grain_slots - load_size - 1] = grain_slots + 5; /* past the snapshot but a real slot id: fine */
    assert(check_layout(system, grain_slots, 1) == NULL);
    free_ids[grain_slots - load_size - 1] = max_slots + 5; /* not a slot id */
    assert(!strcmp(check_layout(system, grain_slots, 1), "free_slots"));
    free_ids[grain_slots - load_size - 1] = grain_slots - 1;
    for (size_t i = 0; i < grain_slots - load_size; ++i) {
        free_ids[i] = (uint32_t)(i % load_size); /* every "free" slot is live */
    }
    assert(!strcmp(check_layout(system, grain_slots, 1), "free_slots"));
    for (uint32_t i = load_size; i < grain_slots; ++i) {
        free_ids[i - load_size] = i;
    }
    ContainerPose skewed = pose;
    skewed.axes[1][0] = 0.5f;
    memcpy(poses[1], &skewed, sizeof skewed);
    assert(!strcmp(check_layout(system, grain_slots, 1), "container_poses"));
    memcpy(poses[1], &pose, sizeof pose);
    write_vector(system + pending_grain_vector, pending, (unsigned char*)pending + 40, pending + queue_capacity);
    assert(!strcmp(check_layout(system, grain_slots, 1), "pending"));
    write_vector(system + pending_grain_vector, pending, pending, pending + queue_capacity);
    assert(check_layout(system, grain_slots, 1) == NULL);

    /* Toggling ON with a load waits for it to settle before locking the target. */
    reset_refill();
    update_refill(&api, site, "test");
    assert(load_ceiling == 0);
    tick += settle_ms;
    update_refill(&api, site, "test");
    assert(load_ceiling == load_size && close_to(fill_top, 0.8f));

    /* Regression (0.3.4 live run): ON mid-scoop with 25 grains must not lock target=25. */
    reset_refill();
    for (size_t i = 25; i < load_size; ++i) {
        grains[i].alive = 0;
    }
    update_refill(&api, site, "test");
    tick += settle_ms;
    update_refill(&api, site, "test");
    assert(load_ceiling == 0);
    for (size_t i = 25; i < load_size; ++i) {
        grains[i].alive = 1;
    }
    tick += sample_period_ms;
    update_refill(&api, site, "test");
    tick += settle_ms;
    update_refill(&api, site, "test");
    assert(load_ceiling == load_size && held_count == load_size);

    grains[load_size] = grains[0];
    tick += sample_period_ms;
    update_refill(&api, site, "test");
    assert(load_ceiling == load_size);
    grains[load_size].alive = 0;
    tick += settle_ms;
    update_refill(&api, site, "test");
    assert(held_count == load_size);
    machine = 2;
    update_refill(&api, site, "test");
    assert(load_ceiling == load_size && held_machine == 1);
    machine = 1;

    for (size_t i = 0; i < 16; ++i) {
        spill_templates[i] = &held[i].grain;
        pour_out(&grains[i]);
    }
    for (size_t i = 16; i < load_size; ++i) {
        grains[i].local[1] = 0.6f;
        apply_pose(&pose, &grains[i]);
    }
    assert(find_spill_direction() && inward == 1.0f);
    memcpy(snapshot, grains, sizeof grains);
    queue_batch(&api, "test", system, grain_slots, 240, tick);
    assert(native_accepted == 16 && reservation_count == 16 && placement_depth >= 0.18f);
    for (size_t i = 0; i < 16; ++i) {
        const Grain* request = &pending[i];
        assert(container_of(request) == 1 && request->local[2] >= 0.18f);
        assert(close_to(request->local[1], 0.1f));
        assert(close_to(request->world[1], 20 + request->local[2]));
        assert(close_to(request->world[2], 30 - request->local[1]));
        assert(close_to(request->velocity[0], 2));
        assert(close_to(request->velocity[1], 3 + request->local[1]));
        assert(close_to(request->velocity[2], 4 + request->local[2]));
    }
    tick += 500;
    reconcile_reservations(system, grain_slots);
    queue_batch(&api, "test", system, grain_slots, 240, tick);
    assert(native_accepted == 16 && reservation_count == 16);
    consume(system);
    reconcile_reservations(system, grain_slots);
    assert(reservation_count == 16 && reservations[0].left_free_list);
    memcpy(snapshot, grains, sizeof grains);
    reconcile_reservations(system, grain_slots);
    assert(reservation_count == 0);

    refill_started = true;
    memcpy(poses[1], &raised, sizeof raised);
    for (size_t i = 16; i < 19; ++i) {
        pour_out(&grains[i]);
    }
    tick += batch_period_ms;
    update_refill(&api, site, "test");
    assert(native_accepted == 19 && reservation_count == 3);
    consume(system);
    tick += batch_period_ms;
    update_refill(&api, site, "test");
    assert(full_while_raised && restored && native_accepted == 19);
    for (size_t i = 19; i < 83; ++i) {
        pour_out(&grains[i]);
    }
    tick += batch_period_ms;
    update_refill(&api, site, "test");
    assert(full_while_raised && native_accepted == 19);
    memcpy(poses[1], &pose, sizeof pose);
    for (size_t i = 83; i < 96; ++i) {
        pour_out(&grains[i]);
    }
    tick += batch_period_ms;
    update_refill(&api, site, "test");
    assert(!full_while_raised && !restored && native_accepted == 35);
    tick += batch_period_ms;
    update_refill(&api, site, "test");
    assert(native_accepted == 51 && reservation_count == 32);
    reset_refill();
    assert(!load_ceiling && reservation_count == 32);
    reset_refill_site();
    assert(reservation_count == 0);

    /* 0.3.3: a loose grain still inside the bucket blocks its pocket (always on since 0.6.0). */
    const RefillOptions defaults = refill_options;
    memset(snapshot, 0, sizeof snapshot);
    for (size_t axis = 0; axis < 3; ++axis) {
        pocket_origin[axis] = -0.1f;
    }
    fill_top = 1.0f;
    spill_z = 0.0f;
    inward = 1.0f;
    target_z = 0.55f;
    held_count = 2;
    held[0].grain = (Grain){.alive = 1, .material = 1, .local = {0.55f, 0.15f, 0.55f}};
    held[1].grain = (Grain){.alive = 1, .material = 1, .local = {1.55f, 0.25f, 0.55f}};
    spill_templates[0] = &held[0].grain;
    snapshot[0] = (Grain){.alive = 1, .material = 1, .local = {0.55f, 0.15f, 0.55f}};
    apply_pose(&raised, &snapshot[0]);
    snapshot[0].local[0] = snapshot[0].local[1] = snapshot[0].local[2] = 0.0f;
    assert(choose_deeper_placements(1, 1, &raised, 1) == 1);
    assert(close_to(deeper_placements[0].local[0], 1.55f) && batch_overlaps == 0);
    assert(batch_gap_loose > 0.9f && !isfinite(batch_gap_tagged));

    /* A held grain 0.13 m away leaves a hole at the fixed hole size 0.9 (0.09 m). */
    snapshot[0] = (Grain){.alive = 1, .material = 1, .tag = 0x8401ff00, .local = {0.55f, 0.15f, 0.68f}};
    apply_pose(&raised, &snapshot[0]);
    assert(choose_deeper_placements(1, 1, &raised, 1) == 1 && close_to(deeper_placements[0].local[0], 0.55f));
    assert(close_to(batch_gap_tagged, 0.13f));
    /* With coarser gravel (0.15 m spacing, gap 0.135 m) the same grain fills that spot. */
    const float measured_spacing = grain_spacing;
    grain_spacing = 0.15f;
    assert(choose_deeper_placements(1, 1, &raised, 1) == 1 && close_to(deeper_placements[0].local[0], 1.55f));
    assert(rejected_filled == 1);
    grain_spacing = measured_spacing;
    snapshot[0].alive = 0;

    /* Bottom-up (0.3.6): an empty bucket fills floor sites first. A site resting on a grain placed in the same
       batch is allowed. A site with nothing under it is rejected as floating. */
    held_count = 3;
    held[2].grain = (Grain){.alive = 1, .material = 1, .local = {0.55f, 0.35f, 0.55f}};
    assert(choose_deeper_placements(1, 1, &raised, 3) == 2 && rejected_floating == 1);
    assert(close_to(deeper_placements[0].local[1], 0.15f));
    held[2].grain.local[1] = 0.25f;
    assert(choose_deeper_placements(1, 1, &raised, 3) == 3 && rejected_floating == 0);
    held_count = 2;


    /* Diagnostics: spacing of a 0.1 m lattice, and ejection classification relative to the bucket. */
    static float lattice[64][3];
    for (size_t i = 0; i < 64; ++i) {
        lattice[i][0] = 0.1f * (float)(i % 4);
        lattice[i][1] = 0.1f * (float)((i / 4) % 4);
        lattice[i][2] = 0.1f * (float)(i / 16);
    }
    float p10;
    assert(close_to(debug_spacing((const float (*)[3])lattice, 64, &p10), 0.1f) && close_to(p10, 0.1f));
    const BucketRegion box = {.min = {0, 0, 0}, .max = {1, 1, 1}, .fill_top = 0.5f};
    float rel, up;
    Grain riding = {.alive = 1, .local = {0.5f, 0.2f, 0.5f}};
    apply_pose(&pose, &riding);
    assert(debug_classify(&riding, &pose, &box, 3.0f, &rel, &up) == motion_normal && rel < 0.001f);
    riding.velocity[0] += 5.0f;
    assert(debug_classify(&riding, &pose, &box, 3.0f, &rel, &up) == motion_ejected && close_to(rel, 5.0f));
    Grain gone = {.alive = 1, .local = {3.0f, 0.2f, 0.5f}};
    apply_pose(&pose, &gone);
    assert(debug_classify(&gone, &pose, &box, 3.0f, &rel, &up) == motion_left);

    /* 0.3.7: untagged grains sitting inside the bucket count toward the target, so a curled-back bucket whose
       new grains stay untagged cannot be overfilled. The batch size setting is clamped to 1-128. */
    region = box;
    memset(snapshot, 0, sizeof snapshot);
    snapshot[3] = riding;
    snapshot[3].tag = 0;
    assert(physical_count(16, 1, &pose, 5) == 6);
    snapshot[3] = gone;
    assert(physical_count(16, 1, &pose, 5) == 5);
    refill_options.batch_size = 64;
    assert(batch_size() == 64);
    refill_options.batch_size = 500;
    assert(batch_size() == max_batch_grains);
    refill_options = defaults;

    /* Tracking: a replacement that spawns fast inside the bucket is counted once as ejected. */
    debug_reset();
    memset(snapshot, 0, sizeof snapshot);
    region = box;
    held_container = 1;
    debug_track(7, 1, tick);
    snapshot[7] = riding;
    snapshot[7].material = 1;
    debug_observe(snapshot, 16, &pose, &box, 1, 3.0f, tick + 50);
    debug_observe(snapshot, 16, &pose, &box, 1, 3.0f, tick + 100);
    debug_observe(snapshot, 16, &pose, &box, 1, 3.0f, tick + 600);
    char line[512];
    assert(!debug_physics_line(tick, line, sizeof line));
    assert(debug_physics_line(tick + 1000, line, sizeof line));
    assert(strstr(line, "spawned=1 finished=1 finished_in_bucket=0 ejected=1 "));

    /* 0.4.0: controller binding parser. */
    PadBinding b;
    assert(pad_parse("Down", &b) && b.count == 1 && b.mask[0] == 0x0002 && !strcmp(b.label, "D-pad Down"));
    assert(pad_parse("down + back", &b) && b.mask[0] == 0x0022 && !strcmp(b.label, "Back + D-pad Down"));
    assert(pad_parse("hold Down", &b) && b.hold[0] && !strcmp(b.label, "Hold D-pad Down"));
    assert(pad_parse("LS+RS or Y", &b) && b.count == 2 && b.mask[0] == 0x00c0 && b.mask[1] == 0x8000);
    assert(!strcmp(b.label, "LS + RS or Y"));
    assert(pad_parse("none", &b) && b.count == 0);
    assert(!pad_parse("banana", &b) && b.count == 0);
    assert(!pad_parse("Down Back", &b) && !pad_parse("Down+", &b) && !pad_parse("", &b));
    assert(!pad_parse("or Down", &b) && !pad_parse("hold", &b) && !pad_parse("none Down", &b));

    /* Press edges: one toggle per press, extra buttons allowed, re-arm on release. */
    assert(pad_parse("Down", &b));
    assert(pad_step(&b, 0x0002, 0, 0, 1000));
    assert(!pad_step(&b, 0x0002, 0, 0, 1100));
    assert(!pad_step(&b, 0x1002, 0, 0, 1150));
    assert(!pad_step(&b, 0x0000, 0, 0, 1200));
    assert(pad_step(&b, 0x1002, 0, 0, 1300));
    /* Hold: fires once at 0.5 s, not again while held, and a short tap does nothing. */
    assert(pad_parse("hold Down", &b));
    assert(!pad_step(&b, 0x0002, 0, 0, 2000));
    assert(!pad_step(&b, 0x0002, 0, 0, 2499));
    assert(pad_step(&b, 0x0002, 0, 0, 2500));
    assert(!pad_step(&b, 0x0002, 0, 0, 3500));
    assert(!pad_step(&b, 0x0000, 0, 0, 3600));
    assert(!pad_step(&b, 0x0002, 0, 0, 3700) && !pad_step(&b, 0x0000, 0, 0, 3800));
    /* Triggers count from half travel. */
    assert(pad_parse("LT+RT", &b));
    assert(!pad_step(&b, 0, 127, 255, 1));
    assert(pad_step(&b, 0, 128, 200, 2));

    /* Player card states. */
    size_t have, want;
    reset_refill_site();
    assert(refill_status(&have, &want) == status_needs_load);
    settling_since = 5;
    assert(refill_status(&have, &want) == status_settling);
    held_count = 10;
    load_ceiling = 4451;
    assert(refill_status(&have, &want) == status_ready && want == 4451);
    refill_started = true;
    last_bucket_count = 3210;
    assert(refill_status(&have, &want) == status_refilling && have == 3210 && want == 4451);
    full_while_raised = true;
    assert(refill_status(&have, &want) == status_full);
    waiting_reason = "large-loader-not-controlled";
    assert(refill_status(&have, &want) == status_wrong_machine);
    queue_uncertain = true;
    assert(refill_status(&have, &want) == status_unavailable);
    reset_refill_site();
    held_count = 0;

    /* 0.5.0: a scan that misses an item leaves refill off ("not available"), without reading the site. */
    GameLayout partial = tested;
    partial.by[layout_container_poses] = found_none;
    refill_set_layout(&partial);
    waiting_reason = NULL;
    tick += sample_period_ms;
    skipped_logs = 0;
    update_refill(&api, site, "test");
    assert(!strcmp(waiting_reason, "game-addresses-not-found") && !held_count);
    assert(skipped_logs == 1 && !strcmp(last_skipped, "refill=skipped reason=container_poses-not-found"));
    assert(refill_status(&have, &want) == status_unavailable);
    /* 0.5.2: the missing item is named once per load, not on every tick or site. */
    waiting_reason = NULL;
    tick += sample_period_ms;
    update_refill(&api, site, "test");
    assert(skipped_logs == 1);
    refill_set_layout(&tested);
    layout_missing = false;
    missing_logged = false;

    /* 0.5.2: no game-ID gate. Another build with a complete layout is not "not available". */
    MLApi other = api;
    other.game_id = "3c3449b46d64";
    reset_refill_site();
    held_count = 0;
    tick += sample_period_ms;
    update_refill(&other, site, "test");
    assert(refill_status(&have, &want) != status_unavailable);
    assert(!waiting_reason || strcmp(waiting_reason, "game-addresses-not-found"));
    reset_refill_site();
    held_count = 0;

    /* 0.6.0: wait reasons are tracked always but logged only in developer mode. */
    snprintf(last_log, sizeof last_log, "none");
    waiting_reason = NULL;
    report_wait(&api, "test", "no-open-spots");
    assert(!strcmp(waiting_reason, "no-open-spots") && !strcmp(last_log, "none"));
    refill_options.developer = true;
    report_wait(&api, "test", "native-grain-queue-full");
    assert(!strcmp(last_log, "refill=waiting reason=native-grain-queue-full"));
    refill_options = defaults;

    /* 0.6.4: which container is the bucket, without positions. Container 0 is a hauler, 1 the bucket. */
    {
        const uintptr_t loader_a = 1, loader_b = 2;
        size_t counts[max_containers] = {0};
        double sums[max_containers][3] = {{0}};
        learned_machine = 0;
        learned_container = -1;
        choice_logged = false;
        counts[1] = 3868; /* 23:14 dump: only the bucket loaded */
        assert(choose_bucket(&api, "test", loader_a, counts, sums) == 1);
        counts[0] = 4; /* 00:07 run: 4 stray grains in the hauler must not block */
        counts[1] = 1645;
        assert(choose_bucket(&api, "test", loader_a, counts, sums) == 1);
        counts[0] = 600; /* two real loads and nothing learned: wait, log once */
        last_log[0] = 0;
        assert(choose_bucket(&api, "test", loader_a, counts, sums) == -1);
        assert(strstr(last_log, "refill=bucket-choice loaded=2") && strstr(last_log, " c0=600 ") &&
               strstr(last_log, " c1=1645 ") && strstr(last_log, "pick=none"));
        last_log[0] = 0;
        assert(choose_bucket(&api, "test", loader_a, counts, sums) == -1 && !last_log[0]);
        /* A locked load teaches the bucket for that machine; then a loaded hauler is ignored. */
        lock_ceiling(&api, "test", loader_a, 1, 1645, grain_slots);
        assert(learned_machine == loader_a && learned_container == 1);
        reset_refill(); /* switching off and on keeps what was learned */
        assert(choose_bucket(&api, "test", loader_a, counts, sums) == 1);
        counts[1] = 0; /* emptied bucket next to a loaded hauler: the hauler is not taken */
        assert(choose_bucket(&api, "test", loader_a, counts, sums) == 1);
        assert(choose_bucket(&api, "test", loader_b, counts, sums) == 0); /* another loader: lone rule */
        reset_refill_site(); /* a new site forgets */
        assert(learned_machine == 0 && learned_container == -1);
        assert(choose_bucket(&api, "test", loader_a, counts, sums) == 0);
        choice_logged = false;
    }

    /* 0.6.5: only runs in a large loader; the choice is kept while out of it. */
    {
        bool wanted = false, running = false;
        assert(mode_step(&wanted, &running, false, true) == mode_needs_loader && !wanted && !running);
        assert(mode_step(&wanted, &running, true, false) == mode_unchanged && !running);
        assert(mode_step(&wanted, &running, true, true) == mode_switched_on && wanted && running);
        assert(mode_step(&wanted, &running, true, false) == mode_unchanged && running);
        assert(mode_step(&wanted, &running, false, false) == mode_paused && wanted && !running);
        assert(mode_step(&wanted, &running, false, false) == mode_unchanged && !running);
        assert(mode_step(&wanted, &running, false, true) == mode_needs_loader && wanted && !running);
        assert(mode_step(&wanted, &running, true, false) == mode_resumed && wanted && running);
        assert(mode_step(&wanted, &running, true, true) == mode_switched_off && !wanted && !running);
        assert(mode_step(&wanted, &running, false, false) == mode_unchanged && !running);
        assert(mode_step(&wanted, &running, true, false) == mode_unchanged && !running); /* off stays off */
    }

    /* 0.6.6: retired rows leave the settings file, out-of-date notes above current rows are rewritten from the
       help text, and the header, values and other text stay byte for byte. */
    {
        check_help_matches_manifest();
        assert(settings_is_retired("Developer_Card ", 15) && settings_is_retired("  toggle  developer card", 24));
        assert(!settings_is_retired("developer cards", 15) && !settings_is_retired("developer", 9));
        const char* toggle_help = current_settings[0].help;
        const char* pad_help = current_settings[1].help;
        const char* batch_help = current_settings[2].help;
        const char* dev_help = current_settings[3].help;
        char before[4096], after[4096];

        /* The player's file as left by 0.3.x-0.6.5: header, retired rows with their notes, current rows with old
           notes (toggle and batch) and current ones (controller and developer mode). */
        snprintf(before, sizeof before,
                 "# Bottomless Bucket\n#\n# Change a key after the = sign.\n\n"
                 "# Toggles test mode.\ntoggle bottomless bucket = Ctrl+Shift+B\n\n"
                 "# on/off. HUD card.\ndebug card = on\n\n"
                 "# 1-3. Cells.\npocket clearance cells = 1\n\n"
                 "# 1-128. New grains.\ngrains per batch = 256\n\n"
                 "# %s\ncontroller toggle = Down\n\n"
                 "# on/off. Developer card.\ndeveloper card = on\n\n"
                 "# Switch key.\ntoggle developer card = Ctrl+Shift+D\n\n"
                 "# %s\ndeveloper mode = off\n", pad_help, dev_help);
        snprintf(after, sizeof after,
                 "# Bottomless Bucket\n#\n# Change a key after the = sign.\n\n"
                 "# %s\ntoggle bottomless bucket = Ctrl+Shift+B\n\n"
                 "# %s\ngrains per batch = 256\n\n"
                 "# %s\ncontroller toggle = Down\n\n"
                 "# %s\ndeveloper mode = off\n", toggle_help, batch_help, pad_help, dev_help);
        check_tidy(before, after, 4, "debug card, pocket clearance cells, developer card, toggle developer card", 2,
                   "toggle bottomless bucket, grains per batch");
        /* Run again on the result: nothing left to do. */
        check_tidy(after, after, 0, "", 0, "");

        /* CRLF (the new note keeps it), a retired row last with no newline, a row without a note (left so), a value
           holding '=', a two-line old note replaced by one line, and a loose-spelled name. */
        snprintf(before, sizeof before,
                 "grains per batch = 64\r\n\r\nhole size = 0.9\r\n\r\n# old\r\n# notes\r\nDeveloper_Mode = on\r\n"
                 "odd = a=b\r\nplacement rule = bottom-up");
        snprintf(after, sizeof after, "grains per batch = 64\r\n\r\n# %s\r\nDeveloper_Mode = on\r\nodd = a=b\r\n",
                 dev_help);
        check_tidy(before, after, 2, "hole size, placement rule", 1, "Developer_Mode");
        /* A comment that is separated by a blank line is not the row's note, and stays. */
        check_tidy("# kept note\n\nhole size = 1\n", "# kept note\n\n", 1, "hole size", 0, "");
        check_tidy("# kept note\n\ndeveloper mode = on\n", "# kept note\n\ndeveloper mode = on\n", 0, "", 0, "");
        check_tidy("", "", 0, "", 0, "");
        /* Output too small: refused, so the caller writes nothing. */
        {
            char tiny[8];
            size_t kept = 0;
            TidyReport report;
            assert(!settings_tidy("# a\ndeveloper mode = on\n", 24, tiny, sizeof tiny, &kept, &report));
        }
    }

    puts("PASS: low pockets, angular motion, delayed readback, exact top-off, raised hold, second pour, "
         "loose-grain occupancy, clearance, ejection diagnostics, developer-only logs, controller binding, "
         "player card states, address gate, any game ID, layout data checks, bucket among loaded containers, "
         "loader-only mode, retired settings rows and refreshed notes");
}
