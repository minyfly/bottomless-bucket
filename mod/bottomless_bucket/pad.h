#pragma once

/* Controller binding for the toggle. Dirt Town reads pads through XInput (part of Windows); the mod reads the
   same button state once per tick. Reading does not take the pad away from the game. */
#include <stdbool.h>
#include <stdint.h>
#include <windows.h>

enum { pad_max_alternatives = 4, pad_hold_ms = 500 };

typedef struct {
    int count;                               /* alternatives; 0 = no binding ("none" or unreadable text) */
    uint16_t mask[pad_max_alternatives];     /* every button in an alternative must be down */
    bool hold[pad_max_alternatives];         /* fire after pad_hold_ms held instead of on press */
    bool down[pad_max_alternatives];
    bool fired[pad_max_alternatives];
    ULONGLONG since[pad_max_alternatives];
    char label[64];                          /* chip text: "D-pad Down", "Hold D-pad Down", "Back + A" */
} PadBinding;

/* Parses "Down", "Back+Down", "hold Down", "LS+RS or Y", "none". False (and an empty binding) for bad text. */
bool pad_parse(const char* text, PadBinding* out);

/* Feeds one poll of pad state. True once when an alternative becomes fully pressed (or reaches the hold time). */
bool pad_step(PadBinding* binding, uint16_t buttons, uint8_t left_trigger, uint8_t right_trigger, ULONGLONG now);

/* Current buttons of all connected pads, OR'd together. Reports nothing pressed while the game is not the
   foreground window. False when XInput could not be loaded. */
bool pad_read(uint16_t* buttons, uint8_t* left_trigger, uint8_t* right_trigger);
