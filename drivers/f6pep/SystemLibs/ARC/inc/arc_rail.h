#ifndef ARC_RAIL_H
#define ARC_RAIL_H
#include "cmddb.h"
#define ARC_MAX_LEVELS 32u
#define ARC_CLIENTS 32u /* r73: was 16; GPU0 has 12 components, the video domains and the video rate also vote MMCX. */

typedef struct arc_io {
    void* ctx;
    int (*owns)(void*, uint64_t);
    int (*read)(void*, uint32_t, uint32_t*);
    /* 1: exact completion, 0: never dispatched, -1: outcome uncertain. */
    int (*write)(void*, uint32_t, uint32_t);
} arc_io_t;

typedef struct arc_client {
    char identity[256];
    uint32_t corner;
    uint8_t used;
} arc_client_t;

typedef struct arc_rail {
    arc_io_t io;
    char name[9];
    uint32_t address;
    uint16_t levels[ARC_MAX_LEVELS];
    uint32_t level_cnt;
    uint32_t boot_floor;
    uint32_t eased_floor; /* arc_ease: takes the place of boot_floor under the clients' votes; 0 = not given up */
    uint64_t epoch;
    arc_client_t clients[ARC_CLIENTS];
    uint8_t bound;
    uint8_t quarantined;
    uint8_t floor_published;
    uint8_t asleep; /* arc_sleep: the level found at boot is given up until the next vote */
} arc_rail_t;

typedef struct arc_bind_diag {
    uint32_t phase, address, aux_length, level_idx, level_cnt;
    uint32_t raw[2];
} arc_bind_diag_t;

/* hold the passive owner mutex. Bind reads ARC state without adopting a firmware vote as a client;
 * retain inherited aggregate floors until verified consumer handoff. */
int arc_bind(arc_rail_t*, const uint8_t*, size_t, const char*, const arc_io_t*, uint64_t);
int arc_bind_ex(arc_rail_t*, const uint8_t*, size_t, const char*, const arc_io_t*, uint64_t,
                arc_bind_diag_t*);
int arc_map(const arc_rail_t*, uint32_t, uint32_t*);
int arc_read(arc_rail_t*, uint32_t*, uint32_t*);
int arc_client_vote(const arc_rail_t*, const char*, uint32_t*, uint32_t*);
int arc_vote(arc_rail_t*, const char*, uint32_t, uint32_t);
int arc_retire(arc_rail_t*);
/* Verified handoff of an inherited rail: with no client left the rail goes to 0 (sleep) / back to the level found at boot (wake). A vote wakes it, too. */
int arc_sleep(arc_rail_t*);
int arc_wake(arc_rail_t*);
/* The level found at boot is given up while the rail is in use: from now on the highest vote counts, but never less than `least`. Only when every
 * user of the rail has a vote of its own. Power down (arc_dissolve, arc_wake, arc_retire) still leaves the rail as it was found. */
int arc_ease(arc_rail_t*, uint32_t least);
/* Before system sleep: writes down every client's level and lets the rail go back to the level found at boot, so that it can be
 * retired. All or nothing: without room or without the confirmed level the clients stay. */
typedef struct arc_saved {
    char identity[256];
    char name[9];
    uint32_t level;
} arc_saved_t;
int arc_dissolve(arc_rail_t*, arc_saved_t* out, uint32_t room, uint32_t* cnt);
#endif
