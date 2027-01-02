/* f6load: reads the Wi-Fi firmware's answer to "what can you do" (service 69, message 0x24) and makes the order for the power manager from it,
 * and finds the note that the Wi-Fi processor leaves in the shared memory when it crashes.
 * Plain C without Windows, so that it can be tried on a PC. */
#pragma once

#define CAP_MESSAGE 0x24u
#define MV_LEAST 950u           /* icnss2.ko, icnss_update_cpr_info: never less than this */
#define MV_TO 1040u             /* upper limit of the supply pmxr2230-s3 in the device tree. Android does not check it. Its lower limit there, 968, does not count
                                 * for this order: Android sends 950 to 967 as well, and a chip that names such a value must get it */

static unsigned int le(const unsigned char* p, unsigned int n) { unsigned int v = 0; while (n) v = v << 8 | p[--n]; return v; }

/* -1: not the answer with this number; -2: the firmware refuses, its error in *mv; 0: no voltage named; 1: voltage in *mv */
static int cap_voltage(const unsigned char* b, unsigned int n, unsigned short number, unsigned int* mv)
{
    unsigned int p = 7, good = 0, found = 0;
    *mv = 0;
    if (n < 7 || b[0] != 2 || le(b + 1, 2) != number || le(b + 3, 2) != CAP_MESSAGE || le(b + 5, 2) > n - 7) return -1;
    n = 7 + le(b + 5, 2);
    while (n - p >= 3) {
        unsigned int kind = b[p], len = le(b + p + 1, 2);
        p += 3;
        if (len > n - p) return -1;
        if (kind == 2 && len == 4) { if (le(b + p, 2)) { *mv = le(b + p + 2, 2); return -2; } good = 1; }
        if (kind == 0x16 && len == 4) { found = le(b + p, 4); }
        p += len;
    }
    if (!good) return -1;
    *mv = found;
    return found != 0;
}

/* what Android would send; 0 = outside the limits, send nothing */
static unsigned int voltage_to_send(unsigned int mv)
{
    if (mv < MV_LEAST) mv = MV_LEAST;
    return mv <= MV_TO ? mv : 0;
}

/* Looks for that answer among the messages that the Wi-Fi processor has sent to Windows: its mailbox, a ring of 16 KB that starts empty with the processor.
 * ring: a copy of it with the first `tail` bytes once more behind its end, n: size of the copy. A message of the router has 32 bytes in front: version 1,
 * kind 1 = data, from (node 13, port), asks for a receipt, length, to (node, port). Result as cap_voltage, -1: not there (yet) */
#define TAIL 1024u
static int cap_overheard(const unsigned char* ring, unsigned int n, unsigned int* mv)
{
    unsigned int i;
    *mv = 0;
    for (i = 0; n >= TAIL && i < n - TAIL; i += 4) {
        const unsigned char* m = ring + i;
        unsigned int len = le(m + 20, 4);
        int r;
        if (le(m, 4) != 1 || le(m + 4, 4) != 1 || le(m + 8, 4) != 13 || len < 7 || len > TAIL - 32 || m[32] != 2 || le(m + 35, 2) != CAP_MESSAGE || le(m + 37, 2) != len - 7) continue;
        r = cap_voltage(m + 32, len, (unsigned short)le(m + 33, 2), mv);
        if (r >= 0) return r;
    }
    return -1;
}

/* ------------------------------------------------ the crash note ------------------------------------------------
 * The shared memory has a table at its end: one row of 48 bytes per area (place, size, flags, the two hosts it belongs to). In an area the things follow
 * each other from byte 32 on, each with 16 bytes in front (mark A5A5, number, size, fill behind, fill in front). Numbers from the device tree and
 * qcom_q6v5_pas.ko: 626 = the note (text, in the area for everybody), 617 = the Wi-Fi processor's state entries (area of the hosts 0 and 13). */
#define SMEM_TABLE 0x1FF000u
#define SMEM_ROOM 0x200000u
#define HOSTS_ALL 0xFFFEFFFEu
#define NOTE_ITEM 626u
#define STATE_ITEM 617u
#define MAIL_ITEM 480u          /* what the Wi-Fi processor sends to Windows */
#define STATE_CRASHED 1u        /* bit 0 of "slave-kernel" (interrupts of remoteproc-wpss: 0 fatal, 1 ready, 2 handover) */
typedef volatile const unsigned int word_t;

/* place of the area in the shared memory, 0 = not there */
static unsigned int area_of(word_t* table, unsigned int hosts, unsigned int* size)
{
    unsigned int i, n = table[2];
    if (table[0] != 0x434F5424u || n > 84) return 0;
    for (i = 0; i < n; i++) {
        word_t* r = table + 8 + 12 * i;
        unsigned int at = r[0], len = r[1];
        if (r[3] != hosts || !at || len < 32 || at >= SMEM_TABLE || len > SMEM_TABLE - at || (at & 3)) continue;
        *size = len;
        return at;
    }
    return 0;
}
/* place of a thing in its area, 0 = not there */
static unsigned int item_of(word_t* area, unsigned int size, unsigned int number, unsigned int* len)
{
    unsigned int at = 32, end = area[3];
    if (area[0] != 0x54525024u || end > size) return 0;
    while (end >= 16 && at <= end - 16) {
        unsigned int head = area[at / 4], all = area[at / 4 + 1], fill = area[at / 4 + 2], data = at + 16 + (fill >> 16);
        if ((head & 0xFFFFu) != 0xA5A5u || (all & 3) || (fill >> 16 & 3) || data > end || all > end - data || (fill & 0xFFFFu) > all) return 0;
        if (head >> 16 == number) { *len = all - (fill & 0xFFFFu); return data; }
        at = data + all;
    }
    return 0;
}
/* readable text, ends at the first zero. out has room for n characters, the closing zero included */
static void text_of(word_t* p, unsigned int len, char* out, unsigned int n)
{
    unsigned int i, k = 0;
    for (i = 0; i < len && k + 1 < n; i++) {
        unsigned int c = p[i / 4] >> 8 * (i & 3) & 0xFFu;
        if (!c) break;
        out[k++] = c >= 32 && c < 127 ? (char)c : ' ';
    }
    out[k] = 0;
}
/* value of one state entry, 0 = not there */
static unsigned int state_of(word_t* p, unsigned int len, const char* name)
{
    unsigned int i, k, n = len >= 20 ? p[3] >> 16 : 0;
    if (n > 16 || len < 20 || p[0] != 0x504D5324u) return 0;
    for (i = 0; i < n && 20 + 20 * (i + 1) <= len; i++) {
        char t[17];
        text_of(p + 5 + 5 * i, 16, t, sizeof(t));
        for (k = 0; name[k] && name[k] == t[k]; k++) ;
        if (name[k] == t[k]) return p[5 + 5 * i + 4];
    }
    return 0;
}
/* every healthy start leaves "SFR Init: wdog or kernel error suspected." */
static int note_is_news(const char* t) { static const char first[] = "SFR Init"; unsigned int i; if (!t[0]) return 0; for (i = 0; first[i]; i++) if (t[i] != first[i]) return 1; return 0; }
