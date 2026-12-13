#include "scan.h"
#include <stdlib.h>
#include <string.h>
#include <windows.h>

/* How each item is found in the game's code (all x64, as the game's compiler emits it):
   - queue routine: its prologue, which loads the divide-by-3 constant used to count 48-byte records. Exactly one
     match is accepted.
   - free slots, pending: inside the queue routine, the "vector size" idiom
       mov r,[base+d+8] / sub r,[base+d] (or two loads and a sub) ; sar r,s ; [imul r,m with m = movabs magic]
     gives both the field offset d and the record size (2^s, times the inverse of the magic). Free slots must be
     4-byte records and pending 48-byte records.
   - grain-system methods: functions (bounds from the exe's .pdata) that touch both of those fields.
   - site -> grain system: a vote over "lea rcx,[reg+d] ; ... ; call <grain-system method>".
   - container poses and pose stride, grain snapshot: idioms inside grain-system methods (see find_poses and
     find_snapshot). */

typedef struct {
    const uint8_t* b;
    uint32_t size;
    uint32_t code_lo, code_hi;
    const RUNTIME_FUNCTION* fn;
    size_t fn_count;
} Image;

typedef struct {
    uint32_t at;   /* RVA of the sar */
    uint32_t disp; /* vector field offset (begin) */
    uint32_t elem; /* record size in bytes */
    uint8_t base;  /* base register of the field loads */
} CountIdiom;

static const char* const names[layout_items] = {
    "queue", "grain_system", "grain_snapshot", "free_slots", "pending", "container_poses", "pose_stride"};

const char* layout_name(int item) {
    return item >= 0 && item < layout_items ? names[item] : "?";
}

bool known_layout(const char* game_id, GameLayout* out) {
    /* Dirt Town 0.2.0, Steam build 27290801. Found by hand in December 2026 (see project.md). */
    static const struct {
        const char* id;
        uint32_t value[layout_items];
    } table[] = {
        {"5c25db8fe242", {0x12dc740, 0x4a70, 0x4c8, 0x2f8, 0x310, 0x5c8, 0x560}},
    };
    for (size_t i = 0; game_id && i < sizeof table / sizeof table[0]; ++i) {
        if (!strcmp(game_id, table[i].id)) {
            for (int item = 0; item < layout_items; ++item) {
                out->value[item] = table[i].value[item];
                out->by[item] = found_table;
            }
            return true;
        }
    }
    return false;
}

static uint32_t rd32(const Image* im, uint32_t rva) {
    uint32_t v;
    memcpy(&v, im->b + rva, sizeof v);
    return v;
}

static uint64_t rd64(const Image* im, uint32_t rva) {
    uint64_t v;
    memcpy(&v, im->b + rva, sizeof v);
    return v;
}

/* Every page of [p, p+n) is committed and readable, so the scan cannot fault (it runs on a thread of its own,
   outside the loader's fault guard). */
static bool readable(const uint8_t* p, size_t n) {
    const uint8_t* end = p + n;
    while (p < end) {
        MEMORY_BASIC_INFORMATION info;
        if (!VirtualQuery(p, &info, sizeof info) || info.State != MEM_COMMIT ||
            (info.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !info.Protect) {
            return false;
        }
        p = (const uint8_t*)info.BaseAddress + info.RegionSize;
    }
    return true;
}

static bool open_image(const uint8_t* base, size_t mapped_size, Image* im) {
    memset(im, 0, sizeof *im);
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
    if (!base || !readable(base, 0x1000) || dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew <= 0 || dos->e_lfanew > 0x800) {
        return false;
    }
    const IMAGE_NT_HEADERS64* nt = (const IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt->FileHeader.NumberOfSections > 40) {
        return false;
    }
    im->b = base;
    im->size = nt->OptionalHeader.SizeOfImage;
    if (mapped_size && mapped_size < im->size) {
        return false;
    }
    /* The largest executable section is the code. */
    const IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        uint32_t lo = s[i].VirtualAddress, n = s[i].Misc.VirtualSize;
        if ((s[i].Characteristics & IMAGE_SCN_MEM_EXECUTE) && lo < im->size && n <= im->size - lo &&
            n > im->code_hi - im->code_lo) {
            im->code_lo = lo;
            im->code_hi = lo + n;
        }
    }
    const IMAGE_DATA_DIRECTORY* ex = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (nt->OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_EXCEPTION && ex->VirtualAddress &&
        ex->VirtualAddress < im->size && ex->Size <= im->size - ex->VirtualAddress) {
        im->fn = (const RUNTIME_FUNCTION*)(base + ex->VirtualAddress);
        im->fn_count = ex->Size / sizeof(RUNTIME_FUNCTION);
    }
    return im->code_hi - im->code_lo >= 16 && im->fn_count &&
           readable(base + im->code_lo, im->code_hi - im->code_lo) &&
           readable((const uint8_t*)im->fn, im->fn_count * sizeof *im->fn);
}

/* Index of the .pdata entry that starts exactly at rva, or -1. The table is sorted by start. */
static ptrdiff_t function_starting(const Image* im, uint32_t rva) {
    size_t lo = 0, hi = im->fn_count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (im->fn[mid].BeginAddress < rva) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo < im->fn_count && im->fn[lo].BeginAddress == rva ? (ptrdiff_t)lo : -1;
}

/* Index of the .pdata entry containing rva, or -1. */
static ptrdiff_t function_containing(const Image* im, uint32_t rva) {
    size_t lo = 0, hi = im->fn_count;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (im->fn[mid].BeginAddress <= rva) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo && rva < im->fn[lo - 1].EndAddress ? (ptrdiff_t)(lo - 1) : -1;
}

static bool function_bounds(const Image* im, ptrdiff_t index, uint32_t* lo, uint32_t* hi) {
    if (index < 0) {
        return false;
    }
    *lo = im->fn[index].BeginAddress;
    *hi = im->fn[index].EndAddress;
    return *lo >= im->code_lo && *hi <= im->code_hi && *lo < *hi;
}

/* "Pattern" bytes: value and mask, so register fields can be left open. */
typedef struct {
    uint8_t value, mask;
} PatternByte;

/* Queue routine: push r14/rdi/rsi/rbx; sub rsp,imm8 (any size); movabs rax,0xAAAAAAAAAAAAAAAB (divide by 3,
   for 48-byte records); mov r10,rcx. */
static const PatternByte prologue[queue_prologue_size] = {
    {0x41, 0xff}, {0x56, 0xff}, {0x57, 0xff}, {0x56, 0xff}, {0x53, 0xff}, {0x48, 0xff}, {0x83, 0xff},
    {0xec, 0xff}, {0x00, 0x00}, {0x48, 0xff}, {0xb8, 0xff}, {0xab, 0xff}, {0xaa, 0xff}, {0xaa, 0xff},
    {0xaa, 0xff}, {0xaa, 0xff}, {0xaa, 0xff}, {0xaa, 0xff}, {0xaa, 0xff}, {0x49, 0xff}, {0x89, 0xff},
    {0xca, 0xff}};

bool queue_prologue_matches(const uint8_t bytes[queue_prologue_size]) {
    for (size_t k = 0; k < queue_prologue_size; ++k) {
        if ((bytes[k] & prologue[k].mask) != prologue[k].value) {
            return false;
        }
    }
    return true;
}

static size_t find_pattern(const Image* im, const PatternByte* p, size_t n, uint32_t* first) {
    size_t hits = 0;
    for (uint32_t r = im->code_lo; r + n <= im->code_hi; ++r) {
        size_t k = 0;
        while (k < n && (im->b[r + k] & p[k].mask) == p[k].value) {
            ++k;
        }
        if (k == n && !hits++) {
            *first = r;
        }
    }
    return hits;
}

/* A REX.W memory operand [base+disp32] (ModRM mod=10, no SIB) of a 64-bit op at rva. */
static bool mem_operand(const Image* im, uint32_t rva, uint8_t* op, uint32_t* disp, uint8_t* base) {
    uint8_t rex = im->b[rva], m = im->b[rva + 2];
    if ((rex & 0xfa) != 0x48 || (m & 0xc0) != 0x80 || (m & 7) == 4) {
        return false;
    }
    *op = im->b[rva + 1];
    *disp = rd32(im, rva + 3);
    *base = (uint8_t)((m & 7) | ((rex & 1) << 3));
    return true;
}

static uint64_t inverse_mod_2_64(uint64_t odd) {
    uint64_t x = odd; /* Newton: each step doubles the correct low bits (3 -> 6 -> ... -> 96). */
    for (int i = 0; i < 5; ++i) {
        x *= 2 - odd * x;
    }
    return x;
}

/* Every vector-size idiom in [lo, hi). */
static size_t find_counts(const Image* im, uint32_t lo, uint32_t hi, CountIdiom* out, size_t max) {
    size_t n = 0;
    for (uint32_t p = lo + 7; p + 4 <= hi && n < max; ++p) {
        const uint8_t* b = im->b;
        /* sar r64, imm8 */
        if ((b[p] & 0xfe) != 0x48 || b[p + 1] != 0xc1 || (b[p + 2] & 0xf8) != 0xf8 || b[p + 3] < 1 || b[p + 3] > 12) {
            continue;
        }
        uint8_t reg = (uint8_t)((b[p + 2] & 7) | ((b[p] & 1) << 3));
        uint64_t elem = 1ull << b[p + 3];
        /* imul reg, src soon after, with src holding a movabs magic (loaded before the sar or between the two) */
        for (uint32_t q = p + 4; q < p + 40 && q + 4 <= hi; ++q) {
            if ((b[q] & 0xfa) == 0x48 && b[q + 1] == 0x0f && b[q + 2] == 0xaf && (b[q + 3] & 0xc0) == 0xc0 &&
                (((b[q + 3] >> 3) & 7) | (((b[q] >> 2) & 1) << 3)) == reg) {
                uint8_t src = (uint8_t)((b[q + 3] & 7) | ((b[q] & 1) << 3));
                uint64_t magic = 0;
                for (uint32_t r = q - 10; r >= lo && r + 0x200 > q; --r) {
                    if ((b[r] & 0xfe) == 0x48 && (b[r + 1] & 0xf8) == 0xb8 &&
                        ((b[r + 1] & 7) | ((b[r] & 1) << 3)) == src) {
                        magic = rd64(im, r + 2);
                        break;
                    }
                }
                elem = (magic & 1) ? elem * inverse_mod_2_64(magic) : 0;
                break;
            }
        }
        if (!elem || elem >= (1u << 20)) {
            continue;
        }
        /* The nearest pair of field loads [base+d] and [base+d+8] in the 64 bytes before the sar. */
        uint32_t disps[8];
        uint8_t bases[8];
        size_t found = 0;
        bool paired = false;
        for (uint32_t r = p - 7; r >= lo && r + 64 > p && found < 8 && !paired; --r) {
            uint8_t op, base;
            uint32_t disp;
            if (!mem_operand(im, r, &op, &disp, &base) || (op != 0x8b && op != 0x2b)) {
                continue;
            }
            for (size_t j = 0; j < found && !paired; ++j) {
                if (bases[j] == base && (disps[j] == disp + 8 || disp == disps[j] + 8)) {
                    out[n++] = (CountIdiom){p, disp < disps[j] ? disp : disps[j], (uint32_t)elem, base};
                    paired = true;
                }
            }
            disps[found] = disp;
            bases[found++] = base;
        }
    }
    return n;
}

typedef struct {
    uint32_t value;
    unsigned votes;
} Vote;

static void vote(Vote* votes, size_t* count, size_t max, uint32_t value) {
    for (size_t i = 0; i < *count; ++i) {
        if (votes[i].value == value) {
            ++votes[i].votes;
            return;
        }
    }
    if (*count < max) {
        votes[(*count)++] = (Vote){value, 1};
    }
}

/* The winner, if it has at least `quorum` votes and twice as many as any other value. */
static bool winner(const Vote* votes, size_t count, unsigned quorum, uint32_t* value) {
    size_t best = 0;
    for (size_t i = 1; i < count; ++i) {
        if (votes[i].votes > votes[best].votes) {
            best = i;
        }
    }
    if (!count || votes[best].votes < quorum) {
        return false;
    }
    for (size_t i = 0; i < count; ++i) {
        if (i != best && votes[i].votes * 2 > votes[best].votes) {
            return false;
        }
    }
    *value = votes[best].value;
    return true;
}

enum { method_bit = 1, called_bit = 2 };

/* A field offset: 8-aligned and well inside an object. */
static bool plausible_offset(uint32_t disp) {
    return disp >= 8 && disp < 0x100000 && disp % 8 == 0;
}

/* Iterate "lea rcx,[reg+disp32]" whose first call within 48 bytes goes to the start of a function. *r is the
   search position and advances past each hit. */
static bool next_lea_call(const Image* im, uint32_t* r, uint32_t* disp, ptrdiff_t* fn) {
    const uint8_t* b = im->b;
    for (; *r + 7 <= im->code_hi; ++*r) {
        if ((b[*r] & 0xfe) != 0x48 || b[*r + 1] != 0x8d || (b[*r + 2] & 0xf8) != 0x88 || (b[*r + 2] & 7) == 4) {
            continue;
        }
        for (uint32_t q = *r + 7; q < *r + 7 + 48 && q + 5 <= im->code_hi; ++q) {
            if (b[q] != 0xe8) {
                continue;
            }
            ptrdiff_t f = function_starting(im, q + 5 + rd32(im, q + 1));
            if (f >= 0) {
                *disp = rd32(im, *r + 3);
                *fn = f;
                ++*r;
                return true;
            }
            break;
        }
    }
    return false;
}

typedef struct {
    uint32_t disp, elem;
    unsigned count;
} Tally;

static void add_tally(Tally* t, size_t* n, size_t max, uint32_t disp, uint32_t elem) {
    for (size_t i = 0; i < *n; ++i) {
        if (t[i].disp == disp && t[i].elem == elem) {
            ++t[i].count;
            return;
        }
    }
    if (*n < max) {
        t[(*n)++] = (Tally){disp, elem, 1};
    }
}

/* The record size most often seen for a field; false on a tie (a mis-paired load can give a stray size). */
static bool usual_elem(const Tally* t, size_t n, uint32_t disp, uint32_t* elem) {
    unsigned best = 0;
    bool tie = false;
    for (size_t i = 0; i < n; ++i) {
        if (t[i].disp != disp) {
            continue;
        }
        if (t[i].count > best) {
            best = t[i].count;
            *elem = t[i].elem;
            tie = false;
        } else if (t[i].count == best) {
            tie = true;
        }
    }
    return best && !tie;
}

/* "imul r64, r/m64, imm32" (REX.W 69 /r, register form) with the given immediate in [lo, hi). */
static bool has_imul_immediate(const Image* im, uint32_t lo, uint32_t hi, uint32_t value) {
    for (uint32_t r = lo; r + 7 <= hi; ++r) {
        if ((im->b[r] & 0xfa) == 0x48 && im->b[r + 1] == 0x69 && (im->b[r + 2] & 0xc0) == 0xc0 &&
            rd32(im, r + 3) == value) {
            return true;
        }
    }
    return false;
}

/* Size idioms in function f, or none if its .pdata bounds are outside the code. */
static size_t counts_in(const Image* im, ptrdiff_t f, CountIdiom* out, size_t max) {
    uint32_t lo, hi;
    return function_bounds(im, f, &lo, &hi) ? find_counts(im, lo, hi, out, max) : 0;
}

static bool imul_in(const Image* im, ptrdiff_t f, uint32_t value) {
    uint32_t lo, hi;
    return function_bounds(im, f, &lo, &hi) && has_imul_immediate(im, lo, hi, value);
}

int scan_image(const uint8_t* image, size_t mapped_size, GameLayout* out, ScanTrace trace) {
    memset(out, 0, sizeof *out);
    Image im;
    if (!open_image(image, mapped_size, &im)) {
        if (trace) trace("image: not a 64-bit PE image with .pdata");
        return 0;
    }
    if (trace) trace("image: size=%x code=%x-%x functions=%zu", im.size, im.code_lo, im.code_hi, im.fn_count);

    uint32_t queue = 0;
    size_t queue_hits = find_pattern(&im, prologue, sizeof prologue / sizeof prologue[0], &queue);
    if (trace) trace("queue: prologue matches=%zu first=%x", queue_hits, queue);
    uint32_t q_lo, q_hi;
    if (queue_hits != 1 || !function_bounds(&im, function_starting(&im, queue), &q_lo, &q_hi)) {
        return 0;
    }
    out->value[layout_queue_routine] = queue;
    out->by[layout_queue_routine] = found_pattern;

    CountIdiom idioms[64];
    size_t count = find_counts(&im, q_lo, q_hi, idioms, 64);
    uint32_t free_slots = 0, pending = 0;
    for (size_t i = 0; i < count; ++i) {
        if (trace) trace("queue: size idiom at %x field=%x record=%u", idioms[i].at, idioms[i].disp, idioms[i].elem);
        uint32_t* slot = idioms[i].elem == 4 ? &free_slots : idioms[i].elem == 48 ? &pending : NULL;
        if (slot) {
            *slot = !*slot || *slot == idioms[i].disp ? idioms[i].disp : UINT32_MAX;
        }
    }
    int found = 1;
    if (!plausible_offset(free_slots)) {
        free_slots = 0;
    }
    if (!plausible_offset(pending)) {
        pending = 0;
    }
    if (free_slots) {
        out->value[layout_free_slots] = free_slots;
        out->by[layout_free_slots] = found_pattern;
        ++found;
    }
    if (pending) {
        out->value[layout_pending] = pending;
        out->by[layout_pending] = found_pattern;
        ++found;
    }
    if (out->by[layout_free_slots] != found_pattern || out->by[layout_pending] != found_pattern) {
        return found;
    }

    /* Grain-system methods: functions that touch both the free-slot and the pending vector. */
    uint8_t* touches = calloc(im.fn_count, 1);
    if (!touches) {
        return found;
    }
    for (uint32_t r = im.code_lo; r + 7 <= im.code_hi; ++r) {
        uint8_t op, base;
        uint32_t disp;
        if (!mem_operand(&im, r, &op, &disp, &base)) {
            continue;
        }
        uint8_t bit = disp == free_slots || disp == free_slots + 8 ? 1 : disp == pending || disp == pending + 8 ? 2 : 0;
        ptrdiff_t f = bit ? function_containing(&im, r) : -1;
        if (f >= 0) {
            touches[f] |= bit;
        }
    }
    /* Other classes have fields at the same offsets, so a method must also size one of the two vectors with the
       grain system's record sizes: (pending, 48) or (free slots, 4). */
    size_t methods = 0;
    for (size_t f = 0; f < im.fn_count; ++f) {
        bool sized = false;
        if (touches[f] == 3) {
            CountIdiom in[64];
            size_t n = counts_in(&im, f, in, 64);
            for (size_t i = 0; i < n; ++i) {
                sized |= (in[i].disp == pending && in[i].elem == 48) || (in[i].disp == free_slots && in[i].elem == 4);
            }
        }
        touches[f] = sized ? method_bit : 0;
        methods += sized;
    }

    /* Site -> grain system: lea rcx,[reg+d] followed by a call to a grain-system method. */
    Vote votes[64];
    size_t vote_count = 0;
    uint32_t r = im.code_lo, disp;
    ptrdiff_t f;
    while (next_lea_call(&im, &r, &disp, &f)) {
        if (touches[f] & method_bit) {
            vote(votes, &vote_count, 64, disp);
        }
    }
    uint32_t system = 0;
    bool have_system = winner(votes, vote_count, 3, &system) && plausible_offset(system);
    if (trace) trace("system: methods=%zu candidates=%zu best=%x %s", methods, vote_count, system,
                     have_system ? "accepted" : "rejected");
    if (!have_system) {
        free(touches);
        return found;
    }
    out->value[layout_grain_system] = system;
    out->by[layout_grain_system] = found_pattern;
    ++found;

    /* Every function the game calls with rcx = site + grain system is a grain-system method. Tally the vectors
       they size, by field and record size. */
    r = im.code_lo;
    size_t called = 0;
    while (next_lea_call(&im, &r, &disp, &f)) {
        if (disp == system && !(touches[f] & called_bit)) {
            touches[f] |= called_bit;
            ++called;
        }
    }
    Tally tally[256];
    size_t tally_count = 0;
    for (f = 0; f < (ptrdiff_t)im.fn_count; ++f) {
        if (touches[f] & called_bit) {
            CountIdiom in[64];
            size_t n = counts_in(&im, f, in, 64);
            for (size_t i = 0; i < n; ++i) {
                add_tally(tally, &tally_count, 256, in[i].disp, in[i].elem);
            }
        }
    }

    /* Grain snapshot: the one other vector of 48-byte records. Pose vector: the one vector with records of at least
       512 bytes; its record size is the stride, and must also appear as "imul r,r,stride" in one of the methods. */
    uint32_t snapshot = 0, poses = 0, stride = 0;
    size_t snapshot_fields = 0, pose_fields = 0;
    for (size_t i = 0; i < tally_count; ++i) {
        uint32_t elem;
        if (!usual_elem(tally, tally_count, tally[i].disp, &elem) || tally[i].elem != elem ||
            !plausible_offset(tally[i].disp)) {
            continue;
        }
        if (elem == 48 && tally[i].disp != pending) {
            snapshot = tally[i].disp;
            ++snapshot_fields;
        } else if (elem >= 512) {
            poses = tally[i].disp;
            stride = elem;
            ++pose_fields;
        }
    }
    bool stride_used = false;
    for (f = 0; pose_fields == 1 && f < (ptrdiff_t)im.fn_count && !stride_used; ++f) {
        stride_used = (touches[f] & called_bit) && imul_in(&im, f, stride);
    }
    if (trace) trace("system methods: called=%zu snapshot fields=%zu (%x) pose fields=%zu (%x stride %x imul=%d)",
                     called, snapshot_fields, snapshot, pose_fields, poses, stride, stride_used);
    if (snapshot_fields == 1) {
        out->value[layout_grain_snapshot] = snapshot;
        out->by[layout_grain_snapshot] = found_pattern;
        ++found;
    }
    if (pose_fields == 1 && stride_used) {
        out->value[layout_container_poses] = poses;
        out->by[layout_container_poses] = found_pattern;
        out->value[layout_pose_stride] = stride;
        out->by[layout_pose_stride] = found_pattern;
        found += 2;
    }
    free(touches);
    return found;
}
