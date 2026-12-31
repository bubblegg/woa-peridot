/* Screen clock block (0xAF00000) while its rail mmcx is off: a read there would stop the whole phone. Values seen last answer the reads
 * (the checks after a sequence look at the switch once more), writes are refused. The block itself keeps its registers (Android: qcom,retain-regs). */
#ifndef SCREEN_SHADOW_H
#define SCREEN_SHADOW_H
#include <stdint.h>
#define SCREEN_SHADOW_MAX 128u
typedef struct screen_shadow {
    struct {
        uint32_t offset, value;
    } reg[SCREEN_SHADOW_MAX];
    uint32_t cnt, missed; /* missed: reads of something never seen, or writes, while asleep */
    uint8_t asleep;
} screen_shadow_t;

static __inline void screen_shadow_note(screen_shadow_t* s, uint32_t offset, uint32_t value)
{
    uint32_t i;
    for (i = 0u; i < s->cnt; ++i)
        if (s->reg[i].offset == offset)
            break;
    if (i == SCREEN_SHADOW_MAX)
        return;
    if (i == s->cnt)
        s->reg[s->cnt++].offset = offset;
    s->reg[i].value = value;
}

static __inline int screen_shadow_get(screen_shadow_t* s, uint32_t offset, uint32_t* value)
{
    uint32_t i;
    for (i = 0u; i < s->cnt; ++i)
        if (s->reg[i].offset == offset) {
            *value = s->reg[i].value;
            return 1;
        }
    ++s->missed;
    return 0;
}
#endif