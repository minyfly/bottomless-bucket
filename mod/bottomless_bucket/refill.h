#pragma once

#include "modloader.h"
#include "scan.h"
#include <stdbool.h>

/* Live settings from mod_configs\bottomless_bucket.ini. The 0.3.x-0.5.x tuning switches (loose occupancy, hole
   size, placement rule, inherited velocity, ejection speed) are fixed at the values the player signed off in 0.4.0;
   see refill.c. */
typedef struct {
    bool developer;  /* "developer mode": numbers card and the detailed log lines */
    int batch_size;  /* "grains per batch": new grains per 33 ms batch, 1-256 */
} RefillOptions;

extern RefillOptions refill_options;

/* Publish the game addresses found at load (any thread, once). Refill waits until then. */
void refill_set_layout(const GameLayout* found);

void reset_refill(void);
void reset_refill_site(void);

/* "large_loader" or "large_loader_<digits>" (a second loader in a save). */
bool refill_is_large_loader(const char* machine_name);

/* On/off (0.6.5). `wanted` is the player's choice and is kept while out of the loader; `running` is
   wanted && driving a large loader. A press only switches while driving one. */
typedef enum {
    mode_unchanged,
    mode_switched_on,
    mode_switched_off,
    mode_paused,       /* left the loader while on */
    mode_resumed,      /* back in a loader, still on */
    mode_needs_loader  /* pressed while not driving a large loader: nothing changed */
} ModeChange;

ModeChange mode_step(bool* wanted, bool* running, bool driving, bool pressed);
void update_refill(const MLApi* loader, uintptr_t site, const char* mod_id);
void show_dev_card(const MLApi* loader, const char* key);

/* What the player card shows. */
typedef enum {
    status_needs_load,     /* "Scoop a load to start" */
    status_settling,       /* "Hold the bucket still" */
    status_wrong_machine,  /* "Drive the large loader" */
    status_ready,          /* "Ready: N grains" */
    status_refilling,      /* "Refilling: x of N" */
    status_full,           /* "Full - tip to pour" */
    status_unavailable     /* "Not available in this game version" */
} RefillStatus;

RefillStatus refill_status(size_t* count, size_t* target);
