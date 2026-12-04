#include <math.h>
#include <string.h>

#include "pico.h"
#include "resample.h"

// The output runs at L / M times the input rate (L = 147, M = 160 for
// 48 -> 44.1 kHz). Each output sample sits L-ths of the way between two
// input samples; phase p (0 .. L-1) selects the row of RESAMPLE_TAPS
// coefficients for that offset.
//
// Filter: cutoff at 90 % of the lower rate's Nyquist frequency (19.8 kHz
// between 44.1 and 48 kHz), Kaiser window with beta 7 (about 70 dB
// stopband). 32 taps make the transition band about 5 kHz wide, so content
// between roughly 17 and 22 kHz is attenuated, and a little of what lies
// just above 22.05 kHz aliases when going down to 44.1 kHz. That is fine
// for the default signal; tests that need exact samples use the clip's own
// rate or the loopback.

#define MAX_PHASES   160
#define KAISER_BETA  7.0f
#define CUTOFF       0.9f   // of the lower rate's Nyquist frequency

static int16_t __not_in_flash("resample") coef[MAX_PHASES][RESAMPLE_TAPS]; // Q15, each row sums to 1

static struct {
    bool ready;
    uint32_t L, M;
    uint32_t phase;
    resample_source_t source;

    // History per channel, written twice so that the window
    // hist[c][wp .. wp + TAPS - 1] (oldest first) is contiguous
    int16_t hist[2][2 * RESAMPLE_TAPS];
    uint32_t wp;

    // Input frames fetched from the source in blocks
    int16_t in[16][2];
    uint32_t in_pos, in_len;
} rs;

static uint32_t gcd(uint32_t a, uint32_t b) {
    while (b) { const uint32_t t = a % b; a = b; b = t; }
    return a;
}

static float bessel_i0(float x) {
    const float q = x * x * 0.25f;
    float sum = 1.0f, term = 1.0f;
    for (int k = 1; k < 50; k++) {
        term *= q / (float)(k * k);
        sum += term;
        if (term < sum * 1e-7f) break;
    }
    return sum;
}

bool resample_init(uint32_t in_rate, uint32_t out_rate) {
    rs.ready = false;
    if (in_rate == 0 || out_rate == 0) return false;
    const uint32_t g = gcd(in_rate, out_rate);
    rs.L = out_rate / g;
    rs.M = in_rate / g;
    if (rs.L > MAX_PHASES) return false;

    // Cutoff in cycles per input sample
    const uint32_t lower = in_rate < out_rate ? in_rate : out_rate;
    const float fc = 0.5f * CUTOFF * (float)lower / (float)in_rate;
    const float half = 0.5f * RESAMPLE_TAPS;
    const float i0_beta = bessel_i0(KAISER_BETA);

    for (uint32_t p = 0; p < rs.L; p++) {
        float h[RESAMPLE_TAPS], sum = 0.0f;
        for (int k = 0; k < RESAMPLE_TAPS; k++) {
            // Distance, in input samples, from tap k to the output sample
            const float t = (float)p / (float)rs.L + (half - 1.0f - (float)k);
            const float sinc = t == 0.0f ? 2.0f * fc : sinf(2.0f * (float)M_PI * fc * t) / ((float)M_PI * t);
            const float r = t / half;
            const float w = r * r < 1.0f ? bessel_i0(KAISER_BETA * sqrtf(1.0f - r * r)) / i0_beta : 0.0f;
            h[k] = sinc * w;
            sum += h[k];
        }
        // Unity gain at DC in every phase; the rounding error goes to the
        // largest tap
        int32_t total = 0, top = 0;
        for (int k = 0; k < RESAMPLE_TAPS; k++) {
            coef[p][k] = (int16_t)lrintf(h[k] / sum * 32768.0f);
            total += coef[p][k];
            if (coef[p][k] > coef[p][top]) top = k;
        }
        coef[p][top] = (int16_t)(coef[p][top] + (32768 - total));
    }
    rs.ready = true;
    return true;
}

static inline void push(void) {
    if (rs.in_pos == rs.in_len) {
        rs.source(&rs.in[0][0], 16);
        rs.in_pos = 0;
        rs.in_len = 16;
    }
    const uint32_t wp = rs.wp;
    for (int c = 0; c < 2; c++)
        rs.hist[c][wp] = rs.hist[c][wp + RESAMPLE_TAPS] = rs.in[rs.in_pos][c];
    rs.in_pos++;
    rs.wp = wp + 1 == RESAMPLE_TAPS ? 0 : wp + 1;
}

void resample_start(resample_source_t source) {
    rs.source = source;
    rs.phase = 0;
    rs.wp = 0;
    rs.in_pos = rs.in_len = 0;
    for (int i = 0; i < RESAMPLE_TAPS; i++) push();
}

static inline int32_t to_q31(int32_t acc) { // Q30 -> Q31, saturated
    if (acc > 0x3fffffff) acc = 0x3fffffff;
    if (acc < -0x40000000) acc = -0x40000000;
    return acc * 2;
}

void __no_inline_not_in_flash_func(resample_run)(int32_t (*out)[2], uint32_t n) {
    if (!rs.ready) {
        memset(out, 0, n * sizeof(*out));
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        const int16_t* h = coef[rs.phase];
        const int16_t* a = &rs.hist[0][rs.wp];
        const int16_t* b = &rs.hist[1][rs.wp];
        int32_t l = 0, r = 0;
        for (int k = 0; k < RESAMPLE_TAPS; k++) {
            l += h[k] * a[k];
            r += h[k] * b[k];
        }
        out[i][0] = to_q31(l);
        out[i][1] = to_q31(r);

        rs.phase += rs.M;
        while (rs.phase >= rs.L) {
            rs.phase -= rs.L;
            push();
        }
    }
}
