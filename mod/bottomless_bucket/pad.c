#include "pad.h"
#include <ctype.h>
#include <stdio.h>
#include <string.h>

/* XInput button bits. LT and RT have no bit, so they use two that XInput leaves unused. */
enum {
    pad_up = 0x0001, pad_down = 0x0002, pad_left = 0x0004, pad_right = 0x0008,
    pad_start = 0x0010, pad_back = 0x0020, pad_ls = 0x0040, pad_rs = 0x0080,
    pad_lb = 0x0100, pad_rb = 0x0200, pad_lt = 0x0400, pad_rt = 0x0800,
    pad_a = 0x1000, pad_b = 0x2000, pad_x = 0x4000, pad_y = 0x8000
};

/* Pressed above half travel. */
static const uint8_t trigger_threshold = 128;

typedef struct {
    const char* name;
    uint16_t bit;
    const char* label;
} PadName;

static const PadName pad_names[] = {
    {"a", pad_a, "A"}, {"b", pad_b, "B"}, {"x", pad_x, "X"}, {"y", pad_y, "Y"},
    {"lb", pad_lb, "LB"}, {"rb", pad_rb, "RB"}, {"lt", pad_lt, "LT"}, {"rt", pad_rt, "RT"},
    {"back", pad_back, "Back"}, {"view", pad_back, "Back"}, {"select", pad_back, "Back"},
    {"start", pad_start, "Start"}, {"menu", pad_start, "Start"},
    {"ls", pad_ls, "LS"}, {"rs", pad_rs, "RS"}, {"l3", pad_ls, "LS"}, {"r3", pad_rs, "RS"},
    {"up", pad_up, "D-pad Up"}, {"down", pad_down, "D-pad Down"},
    {"left", pad_left, "D-pad Left"}, {"right", pad_right, "D-pad Right"},
};

static void label_append(char* out, size_t size, const char* text) {
    size_t used = strlen(out);
    if (used < size - 1) {
        snprintf(out + used, size - used, "%s", text);
    }
}

/* Next token: a run of letters/digits, or a single '+'. Returns its length, 0 at the end. */
static size_t next_token(const char** cursor, char* token, size_t size) {
    const char* p = *cursor;
    while (*p == ' ' || *p == '\t') {
        ++p;
    }
    size_t n = 0;
    if (*p == '+') {
        token[n++] = '+';
        ++p;
    } else {
        while (isalnum((unsigned char)*p) || *p == '-') {
            if (n < size - 1) {
                token[n++] = (char)tolower((unsigned char)*p);
            }
            ++p;
        }
    }
    token[n] = '\0';
    *cursor = p;
    return n;
}

bool pad_parse(const char* text, PadBinding* out) {
    memset(out, 0, sizeof *out);
    if (!text) {
        return false;
    }
    char token[16];
    const char* cursor = text;
    bool expect_button = true;  /* at the start of an alternative or after '+' */
    bool alternative_open = false;
    while (next_token(&cursor, token, sizeof token)) {
        if (!strcmp(token, "none") && !out->count && !alternative_open) {
            return next_token(&cursor, token, sizeof token) == 0;
        }
        if (!strcmp(token, "or")) {
            if (expect_button || !alternative_open) {
                goto invalid;
            }
            alternative_open = false;
            continue;
        }
        if (!strcmp(token, "+")) {
            if (expect_button) {
                goto invalid;
            }
            expect_button = true;
            continue;
        }
        if (!alternative_open) {
            if (out->count == pad_max_alternatives) {
                goto invalid;
            }
            alternative_open = true;
            expect_button = true;
            ++out->count;
            if (!strcmp(token, "hold")) {
                out->hold[out->count - 1] = true;
                continue;
            }
        } else if (!expect_button) {
            goto invalid;  /* two buttons without '+' */
        }
        const PadName* found = NULL;
        for (size_t i = 0; i < sizeof pad_names / sizeof pad_names[0]; ++i) {
            if (!strcmp(token, pad_names[i].name)) {
                found = &pad_names[i];
            }
        }
        if (!found) {
            goto invalid;
        }
        out->mask[out->count - 1] |= found->bit;
        expect_button = false;
    }
    if (!out->count || expect_button) {
        goto invalid;
    }
    /* Label in a fixed button order, so "Down+Back" and "Back+Down" read the same. */
    for (int a = 0; a < out->count; ++a) {
        if (a) {
            label_append(out->label, sizeof out->label, " or ");
        }
        if (out->hold[a]) {
            label_append(out->label, sizeof out->label, "Hold ");
        }
        bool first = true;
        uint16_t written = 0;
        for (size_t i = 0; i < sizeof pad_names / sizeof pad_names[0]; ++i) {
            if ((out->mask[a] & pad_names[i].bit) && !(written & pad_names[i].bit)) {
                if (!first) {
                    label_append(out->label, sizeof out->label, " + ");
                }
                label_append(out->label, sizeof out->label, pad_names[i].label);
                written |= pad_names[i].bit;
                first = false;
            }
        }
    }
    return true;
invalid:
    memset(out, 0, sizeof *out);
    return false;
}

bool pad_step(PadBinding* binding, uint16_t buttons, uint8_t left_trigger, uint8_t right_trigger, ULONGLONG now) {
    uint16_t state = buttons & (uint16_t)~(pad_lt | pad_rt);
    state |= left_trigger >= trigger_threshold ? pad_lt : 0;
    state |= right_trigger >= trigger_threshold ? pad_rt : 0;
    bool fire = false;
    for (int a = 0; a < binding->count; ++a) {
        bool pressed = (state & binding->mask[a]) == binding->mask[a];
        if (!pressed) {
            binding->down[a] = false;
            continue;
        }
        if (!binding->down[a]) {
            binding->down[a] = true;
            binding->since[a] = now;
            binding->fired[a] = false;
        }
        if (!binding->fired[a] && (!binding->hold[a] || now - binding->since[a] >= pad_hold_ms)) {
            binding->fired[a] = true;
            fire = true;
        }
    }
    return fire;
}

typedef struct {
    DWORD packet;
    WORD buttons;
    BYTE left_trigger;
    BYTE right_trigger;
    SHORT thumbs[4];
} PadState;

typedef DWORD(WINAPI* GetStateFn)(DWORD user, PadState* state);

static GetStateFn get_state;
static bool load_tried;

static bool load_xinput(void) {
    if (load_tried) {
        return get_state != NULL;
    }
    load_tried = true;
    static const char* const libraries[] = {"xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll"};
    for (size_t i = 0; i < sizeof libraries / sizeof libraries[0] && !get_state; ++i) {
        /* Dirt Town has usually loaded one already; LoadLibrary only adds a reference. */
        HMODULE module = GetModuleHandleA(libraries[i]);
        if (!module) {
            module = LoadLibraryA(libraries[i]);
        }
        if (module) {
            get_state = (GetStateFn)(void (*)(void))GetProcAddress(module, "XInputGetState");
        }
    }
    return get_state != NULL;
}

bool pad_read(uint16_t* buttons, uint8_t* left_trigger, uint8_t* right_trigger) {
    *buttons = 0;
    *left_trigger = 0;
    *right_trigger = 0;
    if (!load_xinput()) {
        return false;
    }
    /* Like the loader's keys, only listen while the game window is in front. */
    DWORD owner = 0;
    HWND front = GetForegroundWindow();
    if (!front || !GetWindowThreadProcessId(front, &owner) || owner != GetCurrentProcessId()) {
        return true;
    }
    for (DWORD user = 0; user < 4; ++user) {
        PadState state;
        if (get_state(user, &state) == ERROR_SUCCESS) {
            *buttons |= state.buttons;
            *left_trigger = state.left_trigger > *left_trigger ? state.left_trigger : *left_trigger;
            *right_trigger = state.right_trigger > *right_trigger ? state.right_trigger : *right_trigger;
        }
    }
    return true;
}
