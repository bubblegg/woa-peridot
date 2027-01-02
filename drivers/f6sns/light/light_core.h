/* f6light - what the light sensor under the screen really means, without Windows calls. Android's calculation (Xiaomi's sensor service) with one difference: how much of the screen's own light the
 * sensor sees. Android asks neural networks that were trained on Android's colours; for Windows it was measured instead, on a phone with the screen 36 0f 0b, 2027-01-02:
 * - colours at seven brightness levels: the screen is an ordinary one (exponent 2.2, a little less when it is very dark) and red, green and blue simply add up;
 * - white discs and edges around the sensor: how strongly it sees every place, for visible and infrared light.
 * Android's own numbers for the screen 42 02 0a say nearly the same. The phone's own calibration comes from light.bin, made by owner\make_light.py out of the owner's own backup. */
#pragma once
#include <math.h>
#include <string.h>

#pragma pack(push, 1)
struct LightSet {
    unsigned own, spare;                                               /* has this phone its own calibration? */
    double white[2], scale, coef[7];                                   /* what the sensor sees of a white screen at full brightness: visible, infrared; its sensitivity; the formula for lux */
};
struct LightFile { char magic[4]; unsigned version, size, spare; LightSet set[2]; };
#pragma pack(pop)
static_assert(sizeof(LightFile) == 192, "light.bin");
/* the area around the sensor in the panel's own upright pixels, in cells of 5 x 5. The sensor is at 895, 50 */
const int AREA_X = 820, AREA_Y = 0, AREA_W = 150, AREA_H = 125, CELLS_W = 30, CELLS_H = 25, BRIGHT_MAX = 2167;

inline bool light_file_ok(const LightFile* f, unsigned size)
{
    if (size != sizeof(LightFile) || memcmp(f->magic, "F6LT", 4) || f->version != 3 || f->size != size) return false;
    for (const LightSet& s : f->set) if (!(s.white[0] > 0) || !(s.white[1] > 0) || !(s.scale > 0)) return false;
    return true;
}

class Light {
    const LightSet* s = nullptr;
    float view[2][CELLS_W * CELLS_H];                                  /* how much of visible and infrared light comes from each cell, together 1 */
    double pow_[256], last_pow = -1;
    double few[11]; int few_n = 0;                                     /* smoothing in the dark */
    double three[3]; int three_n = 0, three_at = 0;

    /* between the measured brightness levels */
    static double between(int brightness, const double* v)
    {
        static const int at[8] = { 0, 65, 217, 433, 758, 1084, 1625, BRIGHT_MAX };
        for (int i = 1; i < 8; i++) if (brightness <= at[i]) return v[i - 1] + (v[i] - v[i - 1]) * (brightness - at[i - 1]) / (at[i] - at[i - 1]);
        return v[7];
    }
    static double bell(double x, double y, double width) { return exp(-(x * x + y * y) / (2 * width * width)) / (width * width); }
public:
    double screen[2] = {}, part[3] = {};                               /* the last picture: the screen's light at the sensor; red, green, blue as a part of full */
    Light()
    {
        double all[2] = {};
        for (int i = 0; i < CELLS_W * CELLS_H; i++) {
            const double x = i % CELLS_W * 5 + 2.5 - 75, y = i / CELLS_W * 5 + 2.5 - 50, r = sqrt((x - 10.4) * (x - 10.4) + (y + 2) * (y + 2));
            view[0][i] = (float)(.568 * bell(x - 8, y + .6, 9.28) + .432 * bell(x - 8, y + .6, 21.64)); view[1][i] = (float)(1 / (1 + exp((r - 34.8) / 5.6)));
            for (int k = 0; k < 2; k++) all[k] += view[k][i];
        }
        for (int k = 0; k < 2; k++) for (float& v : view[k]) v = (float)(v / all[k]);
    }
    void use(const LightSet* set) { s = set; forget(); }
    void forget() { few_n = three_n = three_at = 0; }
    /* rgb: AREA_W x AREA_H pixels, 0xXXRRGGBB, seen with the phone upright. brightness 0 ... 2167 as the panel gets it */
    void picture(const unsigned* rgb, int brightness)
    {
        static const double exponent[8] = { 1.85, 1.85, 2.05, 2.14, 2.2, 2.2, 2.2, 2.2 };
        static const double white[2][8] = { { 0, .0311, .1016, .1868, .3391, .4662, .7041, 1 }, { 0, .0336, .1050, .1940, .3450, .4735, .7095, 1 } };
        static const double colour[2][3] = { { .170, .686, .144 }, { .535, .395, .070 } };
        const double p = between(brightness, exponent); double sum[2][3] = {};
        if (p != last_pow) { for (int i = 0; i < 256; i++) pow_[i] = pow(i / 255.0, p); last_pow = p; }
        for (int y = 0; y < AREA_H; y += 5) for (int x = 0; x < AREA_W; x += 5) {
            double c[3] = {};
            for (int j = y; j < y + 5; j++) for (int i = x; i < x + 5; i++) { const unsigned v = rgb[j * AREA_W + i]; c[0] += pow_[v >> 16 & 255]; c[1] += pow_[v >> 8 & 255]; c[2] += pow_[v & 255]; }
            for (int k = 0; k < 2; k++) for (int i = 0; i < 3; i++) sum[k][i] += c[i] / 25 * view[k][y / 5 * CELLS_W + x / 5];
        }
        for (int i = 0; i < 3; i++) part[i] = sum[0][i];
        for (int k = 0; k < 2; k++) screen[k] = s->white[k] * between(brightness, white[k]) * (colour[k][0] * sum[k][0] + colour[k][1] * sum[k][1] + colour[k][2] * sum[k][2]);
    }
    /* the sensor's two numbers -> lux, after picture() */
    double lux(double visible, double infrared) const
    {
        if (visible > 16700000 || infrared > 16700000) return 200000;                       /* too bright for the sensor */
        visible -= screen[0]; infrared -= screen[1]; if (visible < 0) visible = 0; if (infrared < 0) infrared = 0;
        const double* c = visible > 0 && infrared / visible < s->coef[6] ? s->coef : s->coef + 3;
        const double r = (c[0] * visible + c[1] * infrared) / 25600 * c[2] * s->scale;
        return r > 0 ? r : 0;
    }
    /* steadier: in the dark the mean of up to ten, then the middle one of three; less than 1 counts as dark */
    double steady(double v)
    {
        if (few_n) {
            double m = 0; for (int i = 0; i < few_n; i++) m += few[i];
            m /= few_n;
            if ((m < 8 && fabs(v - m) <= 10) || (m >= 8 && m < 20 && fabs(v - m) <= 8)) {
                const int n = few_n;
                if (few_n == 10) { memmove(few, few + 1, 9 * sizeof(double)); few_n = 9; }
                few[few_n++] = v; v = 0; for (int i = 0; i < n; i++) v += few[i];
                v /= n;
            } else few_n = 0;
        } else few[few_n++] = v;
        three[three_at] = v; three_at = (three_at + 1) % 3; if (three_n < 3) three_n++;
        if (three_n == 3) { const double a = three[0], b = three[1], c = three[2]; v = fmax(fmin(a, b), fmin(fmax(a, b), c)); }
        return v < 1 ? 0 : v;
    }
};
