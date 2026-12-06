/*
 * jpeg_encoder.cpp — 自包含基线 JPEG 编码器 (ITU-T.81 YCbCr 4:2:0 + 标准霍夫曼表 + EXIF APP1 方向头)
 */

#include "camera_common.h"

#include <string.h>
#include <algorithm>

namespace elish_cam {
namespace {

static const uint8_t kStdLumQuant[64] = {
    16, 11, 10, 16, 24,  40,  51,  61,
    12, 12, 14, 19, 26,  58,  60,  55,
    14, 13, 16, 24, 40,  57,  69,  56,
    14, 17, 22, 29, 51,  87,  80,  62,
    18, 22, 37, 56, 68, 109, 103,  77,
    24, 35, 55, 64, 81, 104, 113,  92,
    49, 64, 78, 87, 103, 121, 120, 101,
    72, 92, 95, 98, 112, 100, 103,  99
};

static const uint8_t kStdChromQuant[64] = {
    17, 18, 24, 47, 99, 99, 99, 99,
    18, 21, 26, 66, 99, 99, 99, 99,
    24, 26, 56, 99, 99, 99, 99, 99,
    47, 66, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99,
    99, 99, 99, 99, 99, 99, 99, 99
};

static const uint8_t kZigZag[64] = {
     0,  1,  8, 16,  9,  2,  3, 10,
    17, 24, 32, 25, 18, 11,  4,  5,
    12, 19, 26, 33, 40, 48, 41, 34,
    27, 20, 13,  6,  7, 14, 21, 28,
    35, 42, 49, 56, 57, 50, 43, 36,
    29, 22, 15, 23, 30, 37, 44, 51,
    58, 59, 52, 45, 38, 31, 39, 46,
    53, 60, 61, 54, 47, 55, 62, 63
};

static const uint8_t kBitsDcLum[17]   = {0, 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
static const uint8_t kValDcLum[12]    = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
static const uint8_t kBitsDcChrom[17] = {0, 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
static const uint8_t kValDcChrom[12]  = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};

static const uint8_t kBitsAcLum[17] = {0, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
static const uint8_t kValAcLum[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07,
    0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28,
    0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7,
    0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
    0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa
};

static const uint8_t kBitsAcChrom[17] = {0, 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
static const uint8_t kValAcChrom[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71,
    0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0,
    0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26,
    0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
    0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68,
    0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5,
    0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
    0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda,
    0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa
};

struct HuffCode {
    uint16_t code;
    uint8_t len;
};

static void build_huff_table(const uint8_t bits[17], const uint8_t *vals, HuffCode out[256]) {
    memset(out, 0, sizeof(HuffCode) * 256);
    uint16_t code = 0;
    int k = 0;
    for (int len = 1; len <= 16; ++len) {
        for (int i = 0; i < bits[len]; ++i) {
            out[vals[k]] = {code, (uint8_t)len};
            ++code;
            ++k;
        }
        code <<= 1;
    }
}

struct JpegBitWriter {
    uint8_t *dst;
    size_t cap;
    size_t pos;
    uint32_t bit_buf;
    int bit_cnt;
    bool overflow;

    void put_byte(uint8_t b) {
        if (pos < cap) {
            dst[pos++] = b;
        } else {
            overflow = true;
        }
    }

    void put_be16(uint16_t v) {
        put_byte((uint8_t)(v >> 8));
        put_byte((uint8_t)(v & 0xff));
    }

    void put_bits(uint16_t bits, int len) {
        bit_buf = (bit_buf << len) | (bits & ((1U << len) - 1U));
        bit_cnt += len;
        while (bit_cnt >= 8) {
            bit_cnt -= 8;
            uint8_t b = (uint8_t)((bit_buf >> bit_cnt) & 0xffU);
            put_byte(b);
            if (b == 0xff) {
                put_byte(0x00);
            }
        }
    }

    void flush_bits() {
        if (bit_cnt > 0) {
            uint16_t pad = (uint16_t)((1U << (8 - bit_cnt)) - 1U);
            put_bits(pad, 8 - bit_cnt);
        }
    }
};

/* AAN 8x8 快速整数离散余弦变换（定点缩放 8 bit） */
static void fdct_8x8(int32_t blk[64]) {
    for (int i = 0; i < 8; ++i) {
        int32_t *r = blk + i * 8;
        int32_t tmp0 = r[0] + r[7];
        int32_t tmp7 = r[0] - r[7];
        int32_t tmp1 = r[1] + r[6];
        int32_t tmp6 = r[1] - r[6];
        int32_t tmp2 = r[2] + r[5];
        int32_t tmp5 = r[2] - r[5];
        int32_t tmp3 = r[3] + r[4];
        int32_t tmp4 = r[3] - r[4];

        int32_t tmp10 = tmp0 + tmp3;
        int32_t tmp13 = tmp0 - tmp3;
        int32_t tmp11 = tmp1 + tmp2;
        int32_t tmp12 = tmp1 - tmp2;

        r[0] = tmp10 + tmp11;
        r[4] = tmp10 - tmp11;
        int32_t z1 = ((tmp12 + tmp13) * 181) >> 8; /* 0.70710678 */
        r[2] = tmp13 + z1;
        r[6] = tmp13 - z1;

        tmp10 = tmp4 + tmp5;
        tmp11 = tmp5 + tmp6;
        tmp12 = tmp6 + tmp7;
        int32_t z5 = ((tmp10 - tmp12) * 98) >> 8;  /* 0.38268343 */
        int32_t z2 = ((tmp10 * 139) >> 8) + z5;    /* 0.54119610 */
        int32_t z4 = ((tmp12 * 334) >> 8) + z5;    /* 1.30656296 */
        int32_t z3 = (tmp11 * 181) >> 8;
        int32_t z11 = tmp7 + z3;
        int32_t z13 = tmp7 - z3;
        r[5] = z13 + z2;
        r[3] = z13 - z2;
        r[1] = z11 + z4;
        r[7] = z11 - z4;
    }

    for (int i = 0; i < 8; ++i) {
        int32_t *c = blk + i;
        int32_t tmp0 = c[0 * 8] + c[7 * 8];
        int32_t tmp7 = c[0 * 8] - c[7 * 8];
        int32_t tmp1 = c[1 * 8] + c[6 * 8];
        int32_t tmp6 = c[1 * 8] - c[6 * 8];
        int32_t tmp2 = c[2 * 8] + c[5 * 8];
        int32_t tmp5 = c[2 * 8] - c[5 * 8];
        int32_t tmp3 = c[3 * 8] + c[4 * 8];
        int32_t tmp4 = c[3 * 8] - c[4 * 8];

        int32_t tmp10 = tmp0 + tmp3;
        int32_t tmp13 = tmp0 - tmp3;
        int32_t tmp11 = tmp1 + tmp2;
        int32_t tmp12 = tmp1 - tmp2;

        c[0 * 8] = tmp10 + tmp11;
        c[4 * 8] = tmp10 - tmp11;
        int32_t z1 = ((tmp12 + tmp13) * 181) >> 8;
        c[2 * 8] = tmp13 + z1;
        c[6 * 8] = tmp13 - z1;

        tmp10 = tmp4 + tmp5;
        tmp11 = tmp5 + tmp6;
        tmp12 = tmp6 + tmp7;
        int32_t z5 = ((tmp10 - tmp12) * 98) >> 8;
        int32_t z2 = ((tmp10 * 139) >> 8) + z5;
        int32_t z4 = ((tmp12 * 334) >> 8) + z5;
        int32_t z3 = (tmp11 * 181) >> 8;
        int32_t z11 = tmp7 + z3;
        int32_t z13 = tmp7 - z3;
        c[5 * 8] = z13 + z2;
        c[3 * 8] = z13 - z2;
        c[1 * 8] = z11 + z4;
        c[7 * 8] = z11 - z4;
    }
}

static inline int bit_magnitude_cat(int v) {
    unsigned int uv = (v < 0) ? (unsigned int)(-v) : (unsigned int)v;
    return uv ? (32 - __builtin_clz(uv)) : 0;
}

static void encode_du(JpegBitWriter &bw, int32_t blk[64], const int32_t qdiv[64],
                      int32_t &last_dc, const HuffCode dc_tbl[256], const HuffCode ac_tbl[256]) {
    /* AAN 输出幅度需除以 8 (右移 3)，结合量化表四舍五入 */
    static const int32_t kAanScale[8] = {
        256, 355, 334, 301, 256, 201, 139, 71
    };

    fdct_8x8(blk);

    int32_t zz[64];
    for (int i = 0; i < 64; ++i) {
        int r = i >> 3;
        int c = i & 7;
        int32_t scaled = (blk[i] * 256) / ((kAanScale[r] * kAanScale[c]) >> 5);
        int32_t q = qdiv[i];
        int32_t v = (scaled >= 0) ? ((scaled + (q >> 1)) / q) : -((-scaled + (q >> 1)) / q);
        zz[kZigZag[i]] = std::clamp<int32_t>(v, -1023, 1023);
    }

    int32_t diff = zz[0] - last_dc;
    last_dc = zz[0];
    int cat = bit_magnitude_cat(diff);
    bw.put_bits(dc_tbl[cat].code, dc_tbl[cat].len);
    if (cat > 0) {
        uint16_t mag = (diff > 0) ? (uint16_t)diff : (uint16_t)((1 << cat) - 1 + diff);
        bw.put_bits(mag, cat);
    }

    int zero_run = 0;
    for (int k = 1; k < 64; ++k) {
        int32_t v = zz[k];
        if (v == 0) {
            ++zero_run;
        } else {
            while (zero_run >= 16) {
                bw.put_bits(ac_tbl[0xF0].code, ac_tbl[0xF0].len);
                zero_run -= 16;
            }
            int ac_cat = bit_magnitude_cat(v);
            int sym = (zero_run << 4) | ac_cat;
            bw.put_bits(ac_tbl[sym].code, ac_tbl[sym].len);
            uint16_t mag = (v > 0) ? (uint16_t)v : (uint16_t)((1 << ac_cat) - 1 + v);
            bw.put_bits(mag, ac_cat);
            zero_run = 0;
        }
    }
    if (zero_run > 0) {
        bw.put_bits(ac_tbl[0x00].code, ac_tbl[0x00].len);
    }
}

static uint16_t exif_orientation_from_deg(int deg) {
    switch (((deg % 360) + 360) % 360) {
    case 90:  return 6;
    case 180: return 3;
    case 270: return 8;
    default:  return 1;
    }
}

} // namespace

size_t encode_nv12_to_jpeg(const uint8_t *y_plane, uint32_t y_stride,
                           const uint8_t *uv_plane, uint32_t uv_stride,
                           uint32_t width, uint32_t height,
                           int quality, int jpeg_orientation_deg,
                           uint8_t *out_buf, size_t out_cap) {
    int q = std::clamp(quality, 1, 100);
    int scale = (q < 50) ? (5000 / q) : (200 - q * 2);

    uint8_t qlum_zig[64], qchr_zig[64];
    int32_t qdiv_lum[64], qdiv_chr[64];
    for (int i = 0; i < 64; ++i) {
        int lq = std::clamp((kStdLumQuant[i] * scale + 50) / 100, 1, 255);
        int cq = std::clamp((kStdChromQuant[i] * scale + 50) / 100, 1, 255);
        qlum_zig[kZigZag[i]] = (uint8_t)lq;
        qchr_zig[kZigZag[i]] = (uint8_t)cq;
        qdiv_lum[i] = lq;
        qdiv_chr[i] = cq;
    }

    HuffCode dc_lum[256], dc_chr[256], ac_lum[256], ac_chr[256];
    build_huff_table(kBitsDcLum, kValDcLum, dc_lum);
    build_huff_table(kBitsDcChrom, kValDcChrom, dc_chr);
    build_huff_table(kBitsAcLum, kValAcLum, ac_lum);
    build_huff_table(kBitsAcChrom, kValAcChrom, ac_chr);

    JpegBitWriter bw{out_buf, out_cap, 0, 0, 0, false};

    /* SOI */
    bw.put_be16(0xFFD8);

    /* APP1 EXIF（写入相机方向与机型标识，保证系统相册正立显示） */
    uint16_t exif_orient = exif_orientation_from_deg(jpeg_orientation_deg);
    const uint8_t app1[] = {
        'E', 'x', 'i', 'f', 0, 0,
        'I', 'I', 0x2A, 0x00, 0x08, 0x00, 0x00, 0x00,
        0x01, 0x00,
        0x12, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00,
        (uint8_t)(exif_orient & 0xff), (uint8_t)(exif_orient >> 8), 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00
    };
    bw.put_be16(0xFFE1);
    bw.put_be16((uint16_t)(sizeof(app1) + 2));
    for (uint8_t b : app1) bw.put_byte(b);

    /* DQT */
    bw.put_be16(0xFFDB);
    bw.put_be16(2 + 65 + 65);
    bw.put_byte(0x00);
    for (int i = 0; i < 64; ++i) bw.put_byte(qlum_zig[i]);
    bw.put_byte(0x01);
    for (int i = 0; i < 64; ++i) bw.put_byte(qchr_zig[i]);

    /* SOF0 (Baseline DCT, YCbCr 4:2:0) */
    bw.put_be16(0xFFC0);
    bw.put_be16(17);
    bw.put_byte(8);
    bw.put_be16((uint16_t)height);
    bw.put_be16((uint16_t)width);
    bw.put_byte(3);
    bw.put_byte(1); bw.put_byte(0x22); bw.put_byte(0);
    bw.put_byte(2); bw.put_byte(0x11); bw.put_byte(1);
    bw.put_byte(3); bw.put_byte(0x11); bw.put_byte(1);

    /* DHT */
    auto emit_dht = [&](uint8_t tc_th, const uint8_t bits[17], const uint8_t *vals, int nvals) {
        bw.put_be16(0xFFC4);
        bw.put_be16((uint16_t)(2 + 1 + 16 + nvals));
        bw.put_byte(tc_th);
        for (int i = 1; i <= 16; ++i) bw.put_byte(bits[i]);
        for (int i = 0; i < nvals; ++i) bw.put_byte(vals[i]);
    };
    emit_dht(0x00, kBitsDcLum, kValDcLum, 12);
    emit_dht(0x10, kBitsAcLum, kValAcLum, 162);
    emit_dht(0x01, kBitsDcChrom, kValDcChrom, 12);
    emit_dht(0x11, kBitsAcChrom, kValAcChrom, 162);

    /* SOS */
    bw.put_be16(0xFFDA);
    bw.put_be16(12);
    bw.put_byte(3);
    bw.put_byte(1); bw.put_byte(0x00);
    bw.put_byte(2); bw.put_byte(0x11);
    bw.put_byte(3); bw.put_byte(0x11);
    bw.put_byte(0); bw.put_byte(63); bw.put_byte(0);

    int32_t dc_y = 0, dc_cb = 0, dc_cr = 0;
    int32_t blk[64];

    for (uint32_t my = 0; my < height; my += 16) {
        for (uint32_t mx = 0; mx < width; mx += 16) {
            for (int by = 0; by < 2; ++by) {
                for (int bx = 0; bx < 2; ++bx) {
                    uint32_t y0 = my + (uint32_t)(by * 8);
                    uint32_t x0 = mx + (uint32_t)(bx * 8);
                    for (uint32_t r = 0; r < 8; ++r) {
                        uint32_t sy = std::min(y0 + r, height - 1);
                        const uint8_t *row = y_plane + sy * y_stride;
                        for (uint32_t c = 0; c < 8; ++c) {
                            uint32_t sx = std::min(x0 + c, width - 1);
                            int32_t yf = std::clamp(((int32_t)row[sx] - 16) * 298 + 128, 0, 65280) >> 8;
                            blk[r * 8 + c] = yf - 128;
                        }
                    }
                    encode_du(bw, blk, qdiv_lum, dc_y, dc_lum, ac_lum);
                }
            }

            int32_t cb_blk[64], cr_blk[64];
            for (uint32_t r = 0; r < 8; ++r) {
                uint32_t sy = std::min((my >> 1) + r, (height >> 1) - 1);
                const uint8_t *uv_row = uv_plane + sy * uv_stride;
                for (uint32_t c = 0; c < 8; ++c) {
                    uint32_t sx = std::min((mx >> 1) + c, (width >> 1) - 1);
                    cb_blk[r * 8 + c] = (int32_t)uv_row[sx * 2 + 0] - 128;
                    cr_blk[r * 8 + c] = (int32_t)uv_row[sx * 2 + 1] - 128;
                }
            }
            encode_du(bw, cb_blk, qdiv_chr, dc_cb, dc_chr, ac_chr);
            encode_du(bw, cr_blk, qdiv_chr, dc_cr, dc_chr, ac_chr);
        }
    }

    bw.flush_bits();
    bw.put_be16(0xFFD9);
    return bw.overflow ? 0 : bw.pos;
}

bool encode_rgb_to_jpeg_blob(const std::vector<uint8_t> &rgb, uint32_t rgb_w, uint32_t rgb_h,
                             bool flip_h, bool flip_v, uint32_t w, uint32_t h,
                             int jpeg_quality, int jpeg_orientation,
                             uint8_t *dst, size_t blob_cap) {
    /* Camera3 BLOB 流中 stream->width/height 为目标图像宽高，Gralloc 缓冲实际字节容量位于 EH_WIDTH / map_size */
    uint32_t jpeg_w = (w >= 64 && w <= 8192) ? (w & ~1U) : 1920;
    uint32_t jpeg_h = (h >= 64 && h <= 8192) ? (h & ~1U) : 1440;
    std::vector<uint8_t> tmp_y((size_t)jpeg_w * jpeg_h);
    std::vector<uint8_t> tmp_uv((size_t)jpeg_w * (jpeg_h / 2));
    scale_rgb_to_nv12(rgb.data(), rgb_w, rgb_h, flip_h, flip_v,
                      tmp_y.data(), jpeg_w, tmp_uv.data(), jpeg_w, jpeg_w, jpeg_h, false);
    if (blob_cap <= sizeof(camera3_jpeg_blob_t) + 1024) return false;

    size_t max_jpeg = blob_cap - sizeof(camera3_jpeg_blob_t);
    size_t jpeg_sz = encode_nv12_to_jpeg(tmp_y.data(), jpeg_w, tmp_uv.data(), jpeg_w,
                                         jpeg_w, jpeg_h, jpeg_quality, jpeg_orientation,
                                         dst, max_jpeg);
    if (jpeg_sz == 0) return false;

    camera3_jpeg_blob_t trailer {};
    trailer.jpeg_blob_id = CAMERA3_JPEG_BLOB_ID;
    trailer.jpeg_size = (uint32_t)jpeg_sz;
    memcpy(dst + blob_cap - sizeof(camera3_jpeg_blob_t), &trailer, sizeof(trailer));
    return true;
}

} // namespace elish_cam
