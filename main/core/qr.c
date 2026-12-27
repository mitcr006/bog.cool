#include "core/qr.h"
#include <string.h>

/* ISO/IEC 18004 QR Code Version 2, EC Level M:
 *   Size: 25 x 25 modules
 *   Data codewords: 28 (max 26 byte-mode payload bytes)
 *   EC codewords:   16 (Reed-Solomon over GF(256), poly 0x11D)
 *   Total codewords: 44 (352 bits + 7 remainder zero bits)
 */
#define QR_DATA_CW   28
#define QR_EC_CW     16
#define QR_TOTAL_CW  (QR_DATA_CW + QR_EC_CW)
#define QR_MAX_BYTES 26

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    uint8_t res = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1U) res ^= a;
        bool hi = (a & 0x80U) != 0;
        a <<= 1;
        if (hi) a ^= 0x1DU; /* 0x11D primitive polynomial */
        b >>= 1;
    }
    return res;
}

static void rs_compute_ec(const uint8_t data[QR_DATA_CW], uint8_t ec[QR_EC_CW])
{
    /* Compute RS generator polynomial of degree 16: prod_{i=0..15} (x - alpha^i) */
    uint8_t gen[QR_EC_CW + 1];
    memset(gen, 0, sizeof(gen));
    gen[0] = 1;
    uint8_t root = 1;
    for (int i = 0; i < QR_EC_CW; i++) {
        for (int j = i + 1; j >= 1; j--) {
            gen[j] = (uint8_t)(gen[j - 1] ^ gf_mul(gen[j], root));
        }
        gen[0] = gf_mul(gen[0], root);
        root = gf_mul(root, 2);
    }

    /* Polynomial long division (gen[QR_EC_CW] == 1 is the leading x^16 coeff) */
    memset(ec, 0, QR_EC_CW);
    for (int i = 0; i < QR_DATA_CW; i++) {
        uint8_t factor = (uint8_t)(data[i] ^ ec[0]);
        memmove(&ec[0], &ec[1], QR_EC_CW - 1);
        ec[QR_EC_CW - 1] = 0;
        if (factor) {
            for (int j = 0; j < QR_EC_CW; j++) {
                ec[j] ^= gf_mul(gen[QR_EC_CW - 1 - j], factor);
            }
        }
    }
}

static inline void set_fn(uint8_t *mod, uint8_t *is_fn, int x, int y, uint8_t dark)
{
    if (x < 0 || y < 0 || x >= BOG_QR_SIZE || y >= BOG_QR_SIZE) return;
    int idx = y * BOG_QR_SIZE + x;
    mod[idx] = dark ? 1U : 0U;
    is_fn[idx] = 1U;
}

static void draw_finder(uint8_t *mod, uint8_t *is_fn, int cx, int cy)
{
    for (int dy = -4; dy <= 4; dy++) {
        for (int dx = -4; dx <= 4; dx++) {
            int adx = (dx < 0) ? -dx : dx;
            int ady = (dy < 0) ? -dy : dy;
            int d = (adx > ady) ? adx : ady;
            uint8_t dark = (d != 2 && d != 4) ? 1U : 0U;
            set_fn(mod, is_fn, cx + dx, cy + dy, dark);
        }
    }
}

static void draw_alignment(uint8_t *mod, uint8_t *is_fn, int cx, int cy)
{
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int adx = (dx < 0) ? -dx : dx;
            int ady = (dy < 0) ? -dy : dy;
            int d = (adx > ady) ? adx : ady;
            uint8_t dark = (d != 1) ? 1U : 0U;
            set_fn(mod, is_fn, cx + dx, cy + dy, dark);
        }
    }
}

static uint16_t format_bits_for_mask(int mask)
{
    /* EC Level M = 00 (2 bits), followed by 3-bit mask */
    uint16_t data = (uint16_t)((0U << 3) | ((uint16_t)mask & 7U));
    uint16_t rem = data;
    for (int i = 0; i < 10; i++) {
        rem = (uint16_t)((rem << 1) ^ ((rem >> 9) * 0x537U));
    }
    return (uint16_t)(((data << 10) | rem) ^ 0x5412U);
}

static void draw_format_bits(uint8_t *mod, uint8_t *is_fn, int mask)
{
    uint16_t bits = format_bits_for_mask(mask);

    /* Around top-left finder */
    for (int i = 0; i <= 5; i++) set_fn(mod, is_fn, 8, i, (bits >> i) & 1U);
    set_fn(mod, is_fn, 8, 7, (bits >> 6) & 1U);
    set_fn(mod, is_fn, 8, 8, (bits >> 7) & 1U);
    set_fn(mod, is_fn, 7, 8, (bits >> 8) & 1U);
    for (int i = 9; i < 15; i++) set_fn(mod, is_fn, 14 - i, 8, (bits >> i) & 1U);

    /* Top-right + bottom-left copies */
    for (int i = 0; i < 8; i++) set_fn(mod, is_fn, BOG_QR_SIZE - 1 - i, 8, (bits >> i) & 1U);
    for (int i = 8; i < 15; i++) set_fn(mod, is_fn, 8, BOG_QR_SIZE - 15 + i, (bits >> i) & 1U);
    /* Fixed dark module at (8, 4*V + 9) = (8, 17) */
    set_fn(mod, is_fn, 8, BOG_QR_SIZE - 8, 1U);
}

static bool mask_bit(int mask, int x, int y)
{
    switch (mask) {
        case 0: return ((x + y) % 2) == 0;
        case 1: return (y % 2) == 0;
        case 2: return (x % 3) == 0;
        case 3: return ((x + y) % 3) == 0;
        case 4: return (((y / 2) + (x / 3)) % 2) == 0;
        case 5: return (((x * y) % 2) + ((x * y) % 3)) == 0;
        case 6: return ((((x * y) % 2) + ((x * y) % 3)) % 2) == 0;
        case 7: return ((((x + y) % 2) + ((x * y) % 3)) % 2) == 0;
        default: return false;
    }
}

static int compute_penalty(const uint8_t *mod)
{
    int pen = 0;
    /* Rule 1: adjacent modules in row/col */
    for (int y = 0; y < BOG_QR_SIZE; y++) {
        uint8_t prev = mod[y * BOG_QR_SIZE];
        int run = 1;
        for (int x = 1; x < BOG_QR_SIZE; x++) {
            uint8_t cur = mod[y * BOG_QR_SIZE + x];
            if (cur == prev) {
                run++;
            } else {
                if (run >= 5) pen += 3 + (run - 5);
                prev = cur;
                run = 1;
            }
        }
        if (run >= 5) pen += 3 + (run - 5);
    }
    for (int x = 0; x < BOG_QR_SIZE; x++) {
        uint8_t prev = mod[x];
        int run = 1;
        for (int y = 1; y < BOG_QR_SIZE; y++) {
            uint8_t cur = mod[y * BOG_QR_SIZE + x];
            if (cur == prev) {
                run++;
            } else {
                if (run >= 5) pen += 3 + (run - 5);
                prev = cur;
                run = 1;
            }
        }
        if (run >= 5) pen += 3 + (run - 5);
    }
    /* Rule 2: 2x2 blocks of same colour */
    for (int y = 0; y < BOG_QR_SIZE - 1; y++) {
        for (int x = 0; x < BOG_QR_SIZE - 1; x++) {
            uint8_t c = mod[y * BOG_QR_SIZE + x];
            if (c == mod[y * BOG_QR_SIZE + x + 1] &&
                c == mod[(y + 1) * BOG_QR_SIZE + x] &&
                c == mod[(y + 1) * BOG_QR_SIZE + x + 1]) {
                pen += 3;
            }
        }
    }
    /* Rule 4: dark/light balance */
    int dark = 0;
    for (int i = 0; i < BOG_QR_SIZE * BOG_QR_SIZE; i++) dark += mod[i];
    int total = BOG_QR_SIZE * BOG_QR_SIZE;
    int pct = (dark * 100) / total;
    int diff = (pct >= 50) ? (pct - 50) : (50 - pct);
    pen += (diff / 5) * 10;
    return pen;
}

static void push_bits(uint8_t *buf, int *bit_pos, uint32_t val, int nbits)
{
    for (int i = nbits - 1; i >= 0; i--) {
        if ((val >> i) & 1U) {
            buf[*bit_pos >> 3] |= (uint8_t)(1U << (7 - (*bit_pos & 7)));
        }
        (*bit_pos)++;
    }
}

bool bog_qr_encode(const char *text, bog_qr_t *out)
{
    if (!text || !out) return false;
    size_t len = strlen(text);
    if (len == 0 || len > QR_MAX_BYTES) return false;

    /* 1. Build 28-byte data stream (Byte mode 0100 + 8-bit length + bytes + terminator + pad) */
    uint8_t cw[QR_TOTAL_CW];
    memset(cw, 0, sizeof(cw));
    int bit_pos = 0;
    push_bits(cw, &bit_pos, 0x4U, 4);               /* Byte mode */
    push_bits(cw, &bit_pos, (uint32_t)len, 8);      /* 8-bit count for Version 2 */
    for (size_t i = 0; i < len; i++) {
        push_bits(cw, &bit_pos, (uint8_t)text[i], 8);
    }
    int max_data_bits = QR_DATA_CW * 8;
    int term = max_data_bits - bit_pos;
    if (term > 4) term = 4;
    bit_pos += term; /* zero terminator bits already 0 */
    if (bit_pos & 7) bit_pos = (bit_pos + 7) & ~7;

    static const uint8_t k_pad[2] = { 0xECU, 0x11U };
    int pad_i = 0;
    while (bit_pos < max_data_bits) {
        cw[bit_pos >> 3] = k_pad[pad_i & 1];
        bit_pos += 8;
        pad_i++;
    }

    /* 2. Append 16 Reed-Solomon EC codewords */
    rs_compute_ec(cw, &cw[QR_DATA_CW]);

    /* 3. Place function patterns */
    uint8_t base_mod[BOG_QR_SIZE * BOG_QR_SIZE];
    uint8_t is_fn[BOG_QR_SIZE * BOG_QR_SIZE];
    memset(base_mod, 0, sizeof(base_mod));
    memset(is_fn, 0, sizeof(is_fn));

    draw_finder(base_mod, is_fn, 3, 3);
    draw_finder(base_mod, is_fn, BOG_QR_SIZE - 4, 3);
    draw_finder(base_mod, is_fn, 3, BOG_QR_SIZE - 4);
    draw_alignment(base_mod, is_fn, 18, 18);

    /* Timing patterns */
    for (int i = 8; i < BOG_QR_SIZE - 8; i++) {
        uint8_t dark = ((i & 1) == 0) ? 1U : 0U;
        if (!is_fn[6 * BOG_QR_SIZE + i]) set_fn(base_mod, is_fn, i, 6, dark);
        if (!is_fn[i * BOG_QR_SIZE + 6]) set_fn(base_mod, is_fn, 6, i, dark);
    }
    /* Reserve format info cells */
    draw_format_bits(base_mod, is_fn, 0);

    /* 4. Place 44 codewords (352 bits) + 7 remainder bits in standard zig-zag order */
    int bit_idx = 0;
    const int total_bits = QR_TOTAL_CW * 8;
    bool upward = true;
    for (int right = BOG_QR_SIZE - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5; /* Skip vertical timing column */
        for (int step = 0; step < BOG_QR_SIZE; step++) {
            int y = upward ? (BOG_QR_SIZE - 1 - step) : step;
            for (int dx = 0; dx < 2; dx++) {
                int x = right - dx;
                int idx = y * BOG_QR_SIZE + x;
                if (is_fn[idx]) continue;
                uint8_t bit = 0;
                if (bit_idx < total_bits) {
                    bit = (uint8_t)((cw[bit_idx >> 3] >> (7 - (bit_idx & 7))) & 1U);
                }
                base_mod[idx] = bit;
                bit_idx++;
            }
        }
        upward = !upward;
    }

    /* 5. Pick best mask (0..7) minimizing penalty */
    int best_pen = 0x7FFFFFFF;
    uint8_t trial[BOG_QR_SIZE * BOG_QR_SIZE];
    for (int m = 0; m < 8; m++) {
        memcpy(trial, base_mod, sizeof(trial));
        for (int y = 0; y < BOG_QR_SIZE; y++) {
            for (int x = 0; x < BOG_QR_SIZE; x++) {
                int idx = y * BOG_QR_SIZE + x;
                if (!is_fn[idx] && mask_bit(m, x, y)) {
                    trial[idx] ^= 1U;
                }
            }
        }
        uint8_t dummy_fn[BOG_QR_SIZE * BOG_QR_SIZE];
        draw_format_bits(trial, dummy_fn, m);
        int pen = compute_penalty(trial);
        if (pen < best_pen) {
            best_pen = pen;
            memcpy(out->modules, trial, sizeof(out->modules));
        }
    }
    return true;
}
