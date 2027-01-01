/* f6load: reads the Wi-Fi firmware's answer to "what can you do" (service 69, message 0x24) and makes the order for the power manager from it.
 * Plain C without Windows, so that it can be tried on a PC. */
#pragma once

#define CAP_MESSAGE 0x24u
#define MV_LEAST 950u           /* icnss2.ko, icnss_update_cpr_info: never less than this */
#define MV_FROM 968u            /* limits of the supply pmxr2230-s3 in the device tree */
#define MV_TO 1040u

static unsigned int le(const unsigned char* p, unsigned int n) { unsigned int v = 0; while (n) v = v << 8 | p[--n]; return v; }

/* the question: request, number, message, no content. Returns its length */
static unsigned int cap_ask(unsigned char* b, unsigned short number)
{
    b[0] = 0; b[1] = (unsigned char)number; b[2] = (unsigned char)(number >> 8); b[3] = CAP_MESSAGE; b[4] = 0; b[5] = 0; b[6] = 0;
    return 7;
}

/* -1: not the answer to our question; -2: the firmware refuses, its error in *mv; 0: no voltage named; 1: voltage in *mv */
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
    return mv >= MV_FROM && mv <= MV_TO ? mv : 0;
}
