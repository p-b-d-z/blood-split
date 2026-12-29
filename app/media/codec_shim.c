/*
 * codec_shim.c - Standalone C ABI shim for Blood FFI.
 *
 * Video: OpenH264 (H.264 decode), libde265 (H.265 decode),
 *        x264 (H.264 encode), x265 (H.265 encode).
 * Audio: fdk-aac (AAC-LC encode + raw AU decode).
 *
 * No FFmpeg is used or linked. Single-threaded API; not internally locked.
 */

#include "codec_shim.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

/* OpenH264's codec_def.h and x264.h both define NAL_* enum constants with
 * different types; rename the OpenH264 ones while including its headers. */
#define NAL_UNKNOWN BSC_WELS_NAL_UNKNOWN
#define NAL_SLICE BSC_WELS_NAL_SLICE
#define NAL_SLICE_DPA BSC_WELS_NAL_SLICE_DPA
#define NAL_SLICE_DPB BSC_WELS_NAL_SLICE_DPB
#define NAL_SLICE_DPC BSC_WELS_NAL_SLICE_DPC
#define NAL_SLICE_IDR BSC_WELS_NAL_SLICE_IDR
#define NAL_SEI BSC_WELS_NAL_SEI
#define NAL_SPS BSC_WELS_NAL_SPS
#define NAL_PPS BSC_WELS_NAL_PPS
#define NAL_PRIORITY_DISPOSABLE BSC_WELS_NAL_PRIORITY_DISPOSABLE
#define NAL_PRIORITY_LOW BSC_WELS_NAL_PRIORITY_LOW
#define NAL_PRIORITY_HIGH BSC_WELS_NAL_PRIORITY_HIGH
#define NAL_PRIORITY_HIGHEST BSC_WELS_NAL_PRIORITY_HIGHEST
#include <wels/codec_api.h>
#include <wels/codec_app_def.h>
#include <wels/codec_def.h>
#undef NAL_UNKNOWN
#undef NAL_SLICE
#undef NAL_SLICE_DPA
#undef NAL_SLICE_DPB
#undef NAL_SLICE_DPC
#undef NAL_SLICE_IDR
#undef NAL_SEI
#undef NAL_SPS
#undef NAL_PPS
#undef NAL_PRIORITY_DISPOSABLE
#undef NAL_PRIORITY_LOW
#undef NAL_PRIORITY_HIGH
#undef NAL_PRIORITY_HIGHEST
#include <libde265/de265.h>
#include <x264.h>
#include <x265.h>
#include <fdk-aac/aacdecoder_lib.h>
#include <fdk-aac/aacenc_lib.h>

#define BSC_MAGIC_DEC 0x42534431u
#define BSC_MAGIC_ENC 0x42534531u
#define BSC_MAGIC_ADEC 0x42534144u
#define BSC_MAGIC_AENC 0x42534145u

#define BSC_MAX_DIM 8192
#define BSC_DEC_MAX_QUEUE_BYTES (512ULL * 1024ULL * 1024ULL)
#define BSC_DEC_MAX_QUEUE_FRAMES 1024u
#define BSC_ENC_MAX_QUEUE_BYTES (256ULL * 1024ULL * 1024ULL)
#define BSC_ENC_MAX_QUEUE_PACKETS 4096u
#define BSC_AAC_MAX_QUEUE_BYTES (64ULL * 1024ULL * 1024ULL)
#define BSC_AAC_MAX_QUEUE_PACKETS 8192u

/* ------------------------------------------------------------------ */
/* Error handling                                                     */
/* ------------------------------------------------------------------ */

static char g_last_error[1024] = "no error";

const char *bsc_last_error(void)
{
    return g_last_error;
}

void bsc_set_error(const char *msg)
{
    if (!msg) msg = "unknown error";
    snprintf(g_last_error, sizeof(g_last_error), "%s", msg);
}

static void bsc_errf(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_last_error, sizeof(g_last_error), fmt, ap);
    va_end(ap);
}

static void *bsc_handle_ptr(uint64_t h, uint32_t magic, const char *what)
{
    void *p;
    if (h == 0) {
        bsc_errf("%s: null handle", what);
        return NULL;
    }
    p = (void *)(uintptr_t)h;
    if (*(uint32_t *)p != magic) {
        bsc_errf("%s: invalid handle", what);
        return NULL;
    }
    return p;
}

/* ------------------------------------------------------------------ */
/* Byte buffer helper                                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} BscBuf;

static int buf_reserve(BscBuf *b, size_t extra)
{
    size_t need;
    size_t cap;
    uint8_t *p;
    if (extra > SIZE_MAX - b->len) return 0;
    need = b->len + extra;
    if (need <= b->cap) return 1;
    cap = b->cap ? b->cap : 256;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) { cap = need; break; }
        cap *= 2;
    }
    p = (uint8_t *)realloc(b->data, cap);
    if (!p) return 0;
    b->data = p;
    b->cap = cap;
    return 1;
}

static int buf_append(BscBuf *b, const void *p, size_t n)
{
    if (n == 0) return 1;
    if (!buf_reserve(b, n)) return 0;
    memcpy(b->data + b->len, p, n);
    b->len += n;
    return 1;
}

static int buf_append_be32(BscBuf *b, uint32_t v)
{
    uint8_t t[4];
    t[0] = (uint8_t)(v >> 24);
    t[1] = (uint8_t)(v >> 16);
    t[2] = (uint8_t)(v >> 8);
    t[3] = (uint8_t)v;
    return buf_append(b, t, 4);
}

static void buf_free(BscBuf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

/* ------------------------------------------------------------------ */
/* Pixel conversion: BT.601 limited range, 8-bit I420 <-> RGBA8888    */
/* ------------------------------------------------------------------ */

static inline uint8_t clamp_u8(int v)
{
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

/* YUV (limited range BT.601) -> RGBA (alpha 255) */
static void i420_to_rgba(const uint8_t *y_plane, int y_stride,
                         const uint8_t *u_plane, int u_stride,
                         const uint8_t *v_plane, int v_stride,
                         int w, int h, uint8_t *rgba)
{
    int x, y;
    for (y = 0; y < h; y++) {
        const uint8_t *yp = y_plane + (size_t)y * (size_t)y_stride;
        const uint8_t *up = u_plane + (size_t)(y >> 1) * (size_t)u_stride;
        const uint8_t *vp = v_plane + (size_t)(y >> 1) * (size_t)v_stride;
        uint8_t *op = rgba + (size_t)y * (size_t)w * 4;
        for (x = 0; x < w; x++) {
            int Y = (int)yp[x];
            int U = (int)up[x >> 1] - 128;
            int V = (int)vp[x >> 1] - 128;
            int C = Y - 16;
            int r = (298 * C + 409 * V + 128) >> 8;
            int g = (298 * C - 100 * U - 208 * V + 128) >> 8;
            int b = (298 * C + 516 * U + 128) >> 8;
            op[(size_t)x * 4 + 0] = clamp_u8(r);
            op[(size_t)x * 4 + 1] = clamp_u8(g);
            op[(size_t)x * 4 + 2] = clamp_u8(b);
            op[(size_t)x * 4 + 3] = 255;
        }
    }
}

/* Map output coordinate o in [0, out_n) to a 16.16 fixed-point source
 * coordinate using pixel-center mapping:
 *   ((o + 0.5) * src_n / out_n - 0.5) * 65536
 * clamped to [0, (src_n - 1) * 65536]. */
static int32_t scale_coord_16_16(int o, int out_n, int src_n)
{
    int64_t f;
    int64_t maxf;
    if (src_n <= 1 || out_n <= 0) return 0;
    f = (((int64_t)o * 2 + 1) * (int64_t)src_n * 32768) / (int64_t)out_n - 32768;
    maxf = (int64_t)(src_n - 1) * 65536;
    if (f < 0) f = 0;
    if (f > maxf) f = maxf;
    return (int32_t)f;
}

/* Bilinear sample an 8-bit plane at a 16.16 fixed-point coordinate. */
static int sample_plane_bilinear(const uint8_t *plane, int stride,
                                 int src_w, int src_h,
                                 int32_t fx, int32_t fy)
{
    const uint8_t *r0;
    const uint8_t *r1;
    int x0, x1, y0, y1, wx, wy;
    int top, bot;
    x0 = (int)(fx >> 16);
    x1 = x0 + 1;
    y0 = (int)(fy >> 16);
    y1 = y0 + 1;
    wx = (int)(fx & 0xffff);
    wy = (int)(fy & 0xffff);
    if (x0 >= src_w) { x0 = src_w - 1; x1 = x0; wx = 0; }
    if (x1 >= src_w) x1 = src_w - 1;
    if (y0 >= src_h) { y0 = src_h - 1; y1 = y0; wy = 0; }
    if (y1 >= src_h) y1 = src_h - 1;
    if (x0 == x1) wx = 0;
    if (y0 == y1) wy = 0;
    r0 = plane + (size_t)y0 * (size_t)stride;
    r1 = plane + (size_t)y1 * (size_t)stride;
    top = ((int)r0[x0] * (65536 - wx) + (int)r0[x1] * wx + 32768) >> 16;
    bot = ((int)r1[x0] * (65536 - wx) + (int)r1[x1] * wx + 32768) >> 16;
    return (top * (65536 - wy) + bot * wy + 32768) >> 16;
}

/* YUV (limited range BT.601) -> RGBA (alpha 255) with bilinear scaling. */
static void i420_to_rgba_scaled(const uint8_t *y_plane, int y_stride,
                                const uint8_t *u_plane, int u_stride,
                                const uint8_t *v_plane, int v_stride,
                                int w, int h, int out_w, int out_h,
                                uint8_t *rgba)
{
    int x, y;
    int cw, ch;
    if (w <= 0 || h <= 0 || out_w <= 0 || out_h <= 0) return;
    cw = (w + 1) / 2;
    ch = (h + 1) / 2;
    for (y = 0; y < out_h; y++) {
        int32_t fy = scale_coord_16_16(y, out_h, h);
        int32_t cfy = scale_coord_16_16(y, out_h, ch);
        uint8_t *op = rgba + (size_t)y * (size_t)out_w * 4;
        for (x = 0; x < out_w; x++) {
            int32_t fx = scale_coord_16_16(x, out_w, w);
            int32_t cfx = scale_coord_16_16(x, out_w, cw);
            int Y = sample_plane_bilinear(y_plane, y_stride, w, h, fx, fy);
            int U = sample_plane_bilinear(u_plane, u_stride, cw, ch, cfx, cfy) - 128;
            int V = sample_plane_bilinear(v_plane, v_stride, cw, ch, cfx, cfy) - 128;
            int C = Y - 16;
            int r = (298 * C + 409 * V + 128) >> 8;
            int g = (298 * C - 100 * U - 208 * V + 128) >> 8;
            int b = (298 * C + 516 * U + 128) >> 8;
            op[(size_t)x * 4 + 0] = clamp_u8(r);
            op[(size_t)x * 4 + 1] = clamp_u8(g);
            op[(size_t)x * 4 + 2] = clamp_u8(b);
            op[(size_t)x * 4 + 3] = 255;
        }
    }
}

/* RGBA8888 -> YUV 4:2:0 (limited range BT.601). Requires even w and h. */
static void rgba_to_i420(const uint8_t *rgba, int w, int h,
                         uint8_t *y_plane, int y_stride,
                         uint8_t *u_plane, int u_stride,
                         uint8_t *v_plane, int v_stride)
{
    int x, y;
    int cw = w >> 1;
    int ch = h >> 1;
    for (y = 0; y < h; y++) {
        const uint8_t *rp = rgba + (size_t)y * (size_t)w * 4;
        uint8_t *yp = y_plane + (size_t)y * (size_t)y_stride;
        for (x = 0; x < w; x++) {
            int r = rp[(size_t)x * 4 + 0];
            int g = rp[(size_t)x * 4 + 1];
            int b = rp[(size_t)x * 4 + 2];
            int Y = 16 + ((66 * r + 129 * g + 25 * b + 128) >> 8);
            yp[x] = clamp_u8(Y);
        }
    }
    for (y = 0; y < ch; y++) {
        const uint8_t *r0 = rgba + (size_t)(y * 2) * (size_t)w * 4;
        const uint8_t *r1 = rgba + (size_t)(y * 2 + 1) * (size_t)w * 4;
        uint8_t *up = u_plane + (size_t)y * (size_t)u_stride;
        uint8_t *vp = v_plane + (size_t)y * (size_t)v_stride;
        for (x = 0; x < cw; x++) {
            int i00 = (x * 2) * 4;
            int i10 = (x * 2 + 1) * 4;
            int r = r0[i00] + r0[i10] + r1[i00] + r1[i10];
            int g = r0[i00 + 1] + r0[i10 + 1] + r1[i00 + 1] + r1[i10 + 1];
            int b = r0[i00 + 2] + r0[i10 + 2] + r1[i00 + 2] + r1[i10 + 2];
            /* average of 4 pixels: divide by 4 inside the fixed-point sum */
            int U = 128 + ((-38 * r - 74 * g + 112 * b + 512) >> 10);
            int V = 128 + ((112 * r - 94 * g - 18 * b + 512) >> 10);
            up[x] = clamp_u8(U);
            vp[x] = clamp_u8(V);
        }
    }
}

/* ------------------------------------------------------------------ */
/* Annex B helpers                                                    */
/* ------------------------------------------------------------------ */

/* Find next 00 00 01 marker at or after `from`. Returns 1 on success;
 * *marker is index of first 00, *body is index after the 01. */
static int find_start_code(const uint8_t *p, size_t len, size_t from,
                           size_t *marker, size_t *body)
{
    size_t i;
    if (len < 3) return 0;
    for (i = from; i + 3 <= len; i++) {
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) {
            if (marker) *marker = i;
            if (body) *body = i + 3;
            return 1;
        }
    }
    return 0;
}

/* Iterate Annex B NAL units. `state` is cursor; returns 1 with nal/len,
 * 0 when no more NAL units. NAL excludes start code and trailing zero
 * padding bytes. */
static int next_annexb_nal(const uint8_t *p, size_t len, size_t *cursor,
                           const uint8_t **nal, size_t *nal_len)
{
    size_t marker, body, next_marker = 0, end;
    if (!find_start_code(p, len, *cursor, &marker, &body)) {
        *cursor = len;
        return 0;
    }
    if (!find_start_code(p, len, body, &next_marker, NULL)) {
        next_marker = len;
    }
    end = next_marker;
    while (end > body && p[end - 1] == 0) end--;
    *nal = p + body;
    *nal_len = end - body;
    *cursor = next_marker;
    return 1;
}

/* Strip Annex B start code (3 or 4 byte, or leading zeros + 1) from an
 * encoder NAL payload. Returns pointer/length of NAL bytes. */
static void strip_nal_prefix(const uint8_t *p, size_t len,
                             const uint8_t **nal, size_t *nal_len)
{
    size_t off = 0;
    if (len >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1) {
        off = 4;
    } else if (len >= 3 && p[0] == 0 && p[1] == 0 && p[2] == 1) {
        off = 3;
    } else if (len >= 2 && p[0] == 0) {
        size_t i = 0;
        while (i < len && p[i] == 0) i++;
        if (i > 0 && i < len && p[i] == 1 && i <= 4) off = i + 1;
    }
    *nal = p + off;
    *nal_len = len - off;
}

/* ------------------------------------------------------------------ */
/* H.264 POC parsing (for mapping OpenH264 output order to input PTS) */
/* ------------------------------------------------------------------ */

typedef struct {
    int valid;
    int log2_max_frame_num;      /* actual bits (>=4) */
    int poc_type;
    int log2_max_poc_lsb;        /* actual bits (>=4) */
    int delta_pic_order_always_zero_flag;
    int frame_mbs_only_flag;
    int separate_colour_plane_flag;
    int num_ref_frames_in_poc_cycle;
    int offset_for_non_ref_pic;
    int offset_for_top_to_bottom_field;
    int offset_for_ref_frame[256];
} BscSps;

typedef struct {
    int valid;
    int sps_id;
    int bottom_field_pic_order_in_frame_present_flag;
    int redundant_pic_cnt_present_flag;
} BscPps;

typedef struct {
    const uint8_t *buf;
    size_t nbits;
    size_t pos;
    int err;
} BscBits;

static int br_u(BscBits *b, int n)
{
    int v = 0;
    int i;
    if (b->err || n < 0 || n > 32) { b->err = 1; return 0; }
    if ((size_t)n > b->nbits - b->pos) { b->err = 1; return 0; }
    for (i = 0; i < n; i++) {
        size_t p = b->pos + (size_t)i;
        v = (v << 1) | ((b->buf[p >> 3] >> (7 - (p & 7))) & 1);
    }
    b->pos += (size_t)n;
    return v;
}

static uint32_t br_ue(BscBits *b)
{
    int zeros = 0;
    int i;
    uint32_t v;
    if (b->err) return 0;
    while (b->pos < b->nbits && zeros < 32) {
        size_t p = b->pos;
        int bit = (b->buf[p >> 3] >> (7 - (p & 7))) & 1;
        if (bit) break;
        b->pos++;
        zeros++;
    }
    if (zeros >= 32 || b->pos >= b->nbits) { b->err = 1; return 0; }
    b->pos++; /* leading 1 */
    if (zeros > 30) { b->err = 1; return 0; }
    v = 0;
    for (i = 0; i < zeros; i++) {
        int bit = br_u(b, 1);
        if (b->err) return 0;
        v = (v << 1) | (uint32_t)bit;
    }
    return (uint32_t)(((1u << zeros) - 1u) + v);
}

static int32_t br_se(BscBits *b)
{
    uint32_t k = br_ue(b);
    if (k & 1u) return (int32_t)(k / 2 + 1);
    return -(int32_t)(k / 2);
}

/* Remove emulation prevention bytes from an RBSP prefix. Copies at most
 * cap bytes; returns produced length. */
static size_t rbsp_unescape(const uint8_t *src, size_t len, uint8_t *dst, size_t cap)
{
    size_t i, o = 0;
    int zeros = 0;
    for (i = 0; i < len && o < cap; i++) {
        uint8_t c = src[i];
        if (zeros >= 2 && c == 3) {
            zeros = 0;
            continue;
        }
        dst[o++] = c;
        if (c == 0) zeros++;
        else zeros = 0;
    }
    return o;
}

static int parse_sps_rbsp(const uint8_t *rbsp, size_t len, int *sps_id_out, BscSps *out)
{
    BscBits br;
    int profile_idc, flags, level_idc;
    uint32_t sps_id;
    int i;
    memset(out, 0, sizeof(*out));
    br.buf = rbsp;
    br.nbits = len * 8;
    br.pos = 0;
    br.err = 0;

    profile_idc = br_u(&br, 8);
    flags = br_u(&br, 8);
    level_idc = br_u(&br, 8);
    (void)flags;
    (void)level_idc;
    sps_id = br_ue(&br);
    if (br.err || sps_id > 31) return 0;
    *sps_id_out = (int)sps_id;

    if (profile_idc == 100 || profile_idc == 110 || profile_idc == 122 ||
        profile_idc == 244 || profile_idc == 44 || profile_idc == 83 ||
        profile_idc == 86 || profile_idc == 118 || profile_idc == 128 ||
        profile_idc == 138 || profile_idc == 139 || profile_idc == 134 ||
        profile_idc == 135) {
        uint32_t chroma_format_idc = br_ue(&br);
        if (chroma_format_idc == 3) {
            out->separate_colour_plane_flag = br_u(&br, 1);
        }
        (void)br_ue(&br); /* bit_depth_luma_minus8 */
        (void)br_ue(&br); /* bit_depth_chroma_minus8 */
        (void)br_u(&br, 1); /* qpprime_y_zero_transform_bypass_flag */
        if (br_u(&br, 1)) { /* seq_scaling_matrix_present_flag */
            int n = (chroma_format_idc != 3) ? 8 : 12;
            for (i = 0; i < n && !br.err; i++) {
                if (br_u(&br, 1)) {
                    int size = (i < 6) ? 16 : 64;
                    int last = 8;
                    int next = 8;
                    int j;
                    for (j = 0; j < size && !br.err; j++) {
                        if (next != 0) {
                            int delta = br_se(&br);
                            next = (last + delta + 256) % 256;
                        }
                        last = (next == 0) ? last : next;
                    }
                }
            }
        }
    }
    if (br.err) return 0;

    {
        uint32_t v = br_ue(&br); /* log2_max_frame_num_minus4 */
        if (br.err || v > 12) return 0;
        out->log2_max_frame_num = (int)v + 4;
    }
    {
        uint32_t v = br_ue(&br); /* pic_order_cnt_type */
        if (br.err || v > 2) return 0;
        out->poc_type = (int)v;
    }
    if (out->poc_type == 0) {
        uint32_t v = br_ue(&br); /* log2_max_pic_order_cnt_lsb_minus4 */
        if (br.err || v > 12) return 0;
        out->log2_max_poc_lsb = (int)v + 4;
    } else if (out->poc_type == 1) {
        uint32_t n;
        out->delta_pic_order_always_zero_flag = br_u(&br, 1);
        out->offset_for_non_ref_pic = br_se(&br);
        out->offset_for_top_to_bottom_field = br_se(&br);
        n = br_ue(&br);
        if (br.err || n > 255) return 0;
        out->num_ref_frames_in_poc_cycle = (int)n;
        for (i = 0; i < (int)n; i++) {
            out->offset_for_ref_frame[i] = br_se(&br);
            if (br.err) return 0;
        }
    }
    (void)br_ue(&br); /* num_ref_frames */
    (void)br_u(&br, 1); /* gaps_in_frame_num_value_allowed_flag */
    (void)br_ue(&br); /* pic_width_in_mbs_minus1 */
    (void)br_ue(&br); /* pic_height_in_map_units_minus1 */
    out->frame_mbs_only_flag = br_u(&br, 1);
    if (!out->frame_mbs_only_flag) {
        (void)br_u(&br, 1); /* mb_adaptive_frame_field_flag */
    }
    (void)br_u(&br, 1); /* direct_8x8_inference_flag */
    if (br_u(&br, 1)) { /* frame_cropping_flag */
        (void)br_ue(&br);
        (void)br_ue(&br);
        (void)br_ue(&br);
        (void)br_ue(&br);
    }
    /* VUI not needed */
    if (br.err) return 0;
    out->valid = 1;
    return 1;
}

static int parse_pps_rbsp(const uint8_t *rbsp, size_t len, int *pps_id_out, BscPps *out)
{
    BscBits br;
    uint32_t pps_id, sps_id, groups;
    memset(out, 0, sizeof(*out));
    br.buf = rbsp;
    br.nbits = len * 8;
    br.pos = 0;
    br.err = 0;

    pps_id = br_ue(&br);
    sps_id = br_ue(&br);
    if (br.err || pps_id > 255 || sps_id > 31) return 0;
    *pps_id_out = (int)pps_id;
    out->sps_id = (int)sps_id;
    (void)br_u(&br, 1); /* entropy_coding_mode_flag */
    out->bottom_field_pic_order_in_frame_present_flag = br_u(&br, 1);
    groups = br_ue(&br);
    if (br.err) return 0;
    if (groups != 0) return 0; /* slice groups not supported by fallback parser */
    (void)br_ue(&br); /* num_ref_idx_l0_default_active_minus1 */
    (void)br_ue(&br); /* num_ref_idx_l1_default_active_minus1 */
    (void)br_u(&br, 1); /* weighted_pred_flag */
    (void)br_u(&br, 2); /* weighted_bipred_idc */
    (void)br_se(&br); /* pic_init_qp_minus26 */
    (void)br_se(&br); /* pic_init_qs_minus26 */
    (void)br_se(&br); /* chroma_qp_index_offset */
    (void)br_u(&br, 1); /* deblocking_filter_control_present_flag */
    (void)br_u(&br, 1); /* constrained_intra_pred_flag */
    out->redundant_pic_cnt_present_flag = br_u(&br, 1);
    if (br.err) return 0;
    out->valid = 1;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Video decoder state and frame FIFO                                 */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *rgba;
    int64_t w;
    int64_t h;
    int64_t pts_us;
} BscFrame;

typedef struct {
    int64_t pts_us;
    int64_t poc;
    int64_t gop;
} BscPendPts;

typedef struct {
    uint32_t magic;
    int codec;

    ISVCDecoder *svc;
    de265_decoder_context *hevc;

    BscFrame *frames;
    size_t q_head;
    size_t q_count;
    size_t q_cap;
    size_t q_bytes;

    BscPendPts *pend;
    size_t pend_count;
    size_t pend_cap;
    int use_poc;

    /* H.264 POC parser state */
    BscSps sps[32];
    BscPps pps[256];
    int prev_poc_msb;
    int prev_poc_lsb;
    int prev_frame_num;
    int prev_frame_num_offset;
    int64_t gop;
    int64_t last_pts_us;

    int target_enabled;
    int target_matched;
    int target_dropped_after;
    int64_t target_pts_us;
    int32_t scale_w;
    int32_t scale_h;
} BscDec;

static int dec_queue_reserve(BscDec *d, size_t extra)
{
    size_t need = d->q_count + extra;
    size_t cap;
    BscFrame *nf;
    if (d->q_head > 0 && d->q_head + need > d->q_cap) {
        memmove(d->frames, d->frames + d->q_head, d->q_count * sizeof(BscFrame));
        d->q_head = 0;
    }
    if (need <= d->q_cap - d->q_head) return 1;
    cap = d->q_cap ? d->q_cap : 16;
    while (cap - d->q_head < need) cap *= 2;
    nf = (BscFrame *)realloc(d->frames, cap * sizeof(BscFrame));
    if (!nf) return 0;
    d->frames = nf;
    d->q_cap = cap;
    return 1;
}

static int dec_queue_alloc_frame(BscDec *d, int64_t w, int64_t h, int64_t pts_us,
                                 uint8_t **out_buf)
{
    size_t bytes;
    uint8_t *buf;
    BscFrame *f;
    if (w <= 0 || h <= 0 || w > BSC_MAX_DIM || h > BSC_MAX_DIM) return 0;
    if ((uint64_t)w > SIZE_MAX / 4 / (uint64_t)h) return 0;
    bytes = (size_t)w * (size_t)h * 4;
    if (d->q_count >= BSC_DEC_MAX_QUEUE_FRAMES) return 0;
    if (bytes > BSC_DEC_MAX_QUEUE_BYTES || d->q_bytes > BSC_DEC_MAX_QUEUE_BYTES - bytes) return 0;
    if (!dec_queue_reserve(d, 1)) return 0;
    buf = (uint8_t *)malloc(bytes);
    if (!buf) return 0;
    f = &d->frames[d->q_head + d->q_count];
    f->rgba = buf;
    f->w = w;
    f->h = h;
    f->pts_us = pts_us;
    d->q_count++;
    d->q_bytes += bytes;
    *out_buf = buf;
    return 1;
}

static void dec_queue_pop(BscDec *d)
{
    BscFrame *f;
    if (d->q_count == 0) return;
    f = &d->frames[d->q_head];
    d->q_bytes -= (size_t)f->w * (size_t)f->h * 4;
    free(f->rgba);
    f->rgba = NULL;
    d->q_head++;
    d->q_count--;
    if (d->q_count == 0) d->q_head = 0;
}

static void dec_queue_clear(BscDec *d)
{
    while (d->q_count > 0) {
        BscFrame *f = &d->frames[d->q_head];
        free(f->rgba);
        f->rgba = NULL;
        d->q_head++;
        d->q_count--;
    }
    d->q_head = 0;
    d->q_bytes = 0;
}

static int dec_pend_push(BscDec *d, int64_t pts_us, int64_t poc, int64_t gop)
{
    if (d->pend_count == d->pend_cap) {
        size_t cap = d->pend_cap ? d->pend_cap * 2 : 16;
        BscPendPts *np = (BscPendPts *)realloc(d->pend, cap * sizeof(BscPendPts));
        if (!np) return 0;
        d->pend = np;
        d->pend_cap = cap;
    }
    d->pend[d->pend_count].pts_us = pts_us;
    d->pend[d->pend_count].poc = poc;
    d->pend[d->pend_count].gop = gop;
    d->pend_count++;
    return 1;
}

static int64_t dec_pend_pop(BscDec *d, int64_t fallback_pts)
{
    size_t idx = 0;
    int64_t pts;
    if (d->pend_count == 0) return fallback_pts;
    if (d->use_poc) {
        size_t i;
        for (i = 1; i < d->pend_count; i++) {
            const BscPendPts *c = &d->pend[i];
            const BscPendPts *b = &d->pend[idx];
            if (c->gop < b->gop || (c->gop == b->gop && c->poc < b->poc)) idx = i;
        }
    }
    pts = d->pend[idx].pts_us;
    if (idx + 1 < d->pend_count) {
        memmove(&d->pend[idx], &d->pend[idx + 1],
                (d->pend_count - idx - 1) * sizeof(BscPendPts));
    }
    d->pend_count--;
    return pts;
}

static void dec_pend_clear(BscDec *d)
{
    d->pend_count = 0;
}

static int h264_parse_au_poc(BscDec *d, const uint8_t *data, size_t len, int64_t pts_us,
                             int *has_vcl)
{
    size_t cursor = 0;
    const uint8_t *nal;
    size_t nal_len;
    int seen_vcl = 0;
    int parses_ok = 1;
    int64_t poc = 0;
    int64_t gop_to_use = d->gop;

    *has_vcl = 0;
    while (next_annexb_nal(data, len, &cursor, &nal, &nal_len)) {
        int nal_type, nal_ref_idc;
        uint8_t rbsp[4096];
        size_t rlen;
        if (nal_len < 1) continue;
        nal_type = nal[0] & 0x1f;
        nal_ref_idc = (nal[0] >> 5) & 3;
        if (nal_type == 7) {
            int id = 0;
            BscSps tmp;
            rlen = rbsp_unescape(nal + 1, nal_len - 1, rbsp, sizeof(rbsp));
            if (parse_sps_rbsp(rbsp, rlen, &id, &tmp)) {
                d->sps[id] = tmp;
            }
        } else if (nal_type == 8) {
            int id = 0;
            BscPps tmp;
            rlen = rbsp_unescape(nal + 1, nal_len - 1, rbsp, sizeof(rbsp));
            if (parse_pps_rbsp(rbsp, rlen, &id, &tmp)) {
                d->pps[id] = tmp;
            }
        } else if (nal_type == 1 || nal_type == 2 || nal_type == 3 ||
                   nal_type == 4 || nal_type == 5) {
            if (seen_vcl) continue;
            seen_vcl = 1;
            *has_vcl = 1;
            rlen = rbsp_unescape(nal + 1, nal_len - 1, rbsp, sizeof(rbsp));
            {
                BscBits br;
                uint32_t pps_id_u;
                int pps_id, frame_num;
                int field_pic_flag = 0, bottom_field_flag = 0;
                int poc_lsb = 0, delta_bottom = 0, delta0 = 0, delta1 = 0;
                int is_idr = (nal_type == 5);
                BscPps *pps;
                BscSps *sps;
                int computed_poc = 0;
                int ok = 1;

                br.buf = rbsp;
                br.nbits = rlen * 8;
                br.pos = 0;
                br.err = 0;
                (void)br_ue(&br); /* first_mb_in_slice */
                (void)br_ue(&br); /* slice_type */
                pps_id_u = br_ue(&br);
                if (br.err || pps_id_u > 255) {
                    ok = 0;
                } else {
                    pps_id = (int)pps_id_u;
                    if (!d->pps[pps_id].valid) ok = 0;
                }
                if (ok) {
                    pps = &d->pps[pps_id];
                    if (pps->sps_id < 0 || pps->sps_id > 31 || !d->sps[pps->sps_id].valid) ok = 0;
                }
                if (ok) {
                    pps = &d->pps[pps_id];
                    sps = &d->sps[pps->sps_id];
                    if (sps->separate_colour_plane_flag) (void)br_u(&br, 2);
                    frame_num = br_u(&br, sps->log2_max_frame_num);
                    if (!sps->frame_mbs_only_flag) {
                        field_pic_flag = br_u(&br, 1);
                        if (field_pic_flag) bottom_field_flag = br_u(&br, 1);
                    }
                    if (is_idr) (void)br_ue(&br);
                    if (sps->poc_type == 0) {
                        poc_lsb = br_u(&br, sps->log2_max_poc_lsb);
                        if (pps->bottom_field_pic_order_in_frame_present_flag && !field_pic_flag) {
                            delta_bottom = br_se(&br);
                        }
                    } else if (sps->poc_type == 1 && !sps->delta_pic_order_always_zero_flag) {
                        delta0 = br_se(&br);
                        if (pps->bottom_field_pic_order_in_frame_present_flag && !field_pic_flag) {
                            delta1 = br_se(&br);
                        }
                    }
                    if (pps->redundant_pic_cnt_present_flag) (void)br_ue(&br);
                    if (br.err) ok = 0;
                }
                if (ok) {
                    pps = &d->pps[pps_id];
                    sps = &d->sps[pps->sps_id];
                    if (is_idr) {
                        d->gop++;
                        gop_to_use = d->gop;
                        d->prev_poc_msb = 0;
                        d->prev_poc_lsb = 0;
                        d->prev_frame_num = 0;
                        d->prev_frame_num_offset = 0;
                    }
                    if (sps->poc_type == 0) {
                        int max_lsb = 1 << sps->log2_max_poc_lsb;
                        int prev_msb = d->prev_poc_msb;
                        int prev_lsb = d->prev_poc_lsb;
                        int msb;
                        int top, bottom, fpoc;
                        if (poc_lsb < prev_lsb && (prev_lsb - poc_lsb) >= max_lsb / 2) {
                            msb = prev_msb + max_lsb;
                        } else if (poc_lsb > prev_lsb && (poc_lsb - prev_lsb) > max_lsb / 2) {
                            msb = prev_msb - max_lsb;
                        } else {
                            msb = prev_msb;
                        }
                        top = msb + poc_lsb;
                        bottom = top + delta_bottom;
                        fpoc = field_pic_flag ? (bottom_field_flag ? bottom : top)
                                              : (top < bottom ? top : bottom);
                        computed_poc = fpoc;
                        if (nal_ref_idc != 0) {
                            d->prev_poc_msb = msb;
                            d->prev_poc_lsb = poc_lsb;
                        }
                    } else if (sps->poc_type == 1) {
                        int max_frame_num = 1 << sps->log2_max_frame_num;
                        int frame_num_offset;
                        int abs_frame_num;
                        int expected_poc = 0;
                        int top, bottom, fpoc;
                        if (d->prev_frame_num > frame_num) {
                            frame_num_offset = d->prev_frame_num_offset + max_frame_num;
                        } else {
                            frame_num_offset = d->prev_frame_num_offset;
                        }
                        if (sps->num_ref_frames_in_poc_cycle != 0) {
                            abs_frame_num = frame_num_offset + frame_num;
                        } else {
                            abs_frame_num = 0;
                        }
                        if (nal_ref_idc == 0 && abs_frame_num > 0) abs_frame_num--;
                        if (abs_frame_num > 0) {
                            int n = sps->num_ref_frames_in_poc_cycle;
                            int cycle_cnt = (abs_frame_num - 1) / n;
                            int frame_in_cycle = (abs_frame_num - 1) % n;
                            int expected_delta = 0;
                            int i;
                            for (i = 0; i < n; i++) expected_delta += sps->offset_for_ref_frame[i];
                            expected_poc = cycle_cnt * expected_delta;
                            for (i = 0; i <= frame_in_cycle; i++) expected_poc += sps->offset_for_ref_frame[i];
                        }
                        if (nal_ref_idc == 0) expected_poc += sps->offset_for_non_ref_pic;
                        top = expected_poc + delta0;
                        bottom = top + sps->offset_for_top_to_bottom_field + delta1;
                        fpoc = field_pic_flag ? (bottom_field_flag ? bottom : top)
                                              : (top < bottom ? top : bottom);
                        computed_poc = fpoc;
                        d->prev_frame_num = frame_num;
                        d->prev_frame_num_offset = frame_num_offset;
                    } else {
                        int max_frame_num = 1 << sps->log2_max_frame_num;
                        int frame_num_offset;
                        if (d->prev_frame_num > frame_num) {
                            frame_num_offset = d->prev_frame_num_offset + max_frame_num;
                        } else {
                            frame_num_offset = d->prev_frame_num_offset;
                        }
                        if (is_idr) computed_poc = 0;
                        else if (nal_ref_idc == 0) computed_poc = 2 * (frame_num_offset + frame_num) - 1;
                        else computed_poc = 2 * (frame_num_offset + frame_num);
                        d->prev_frame_num = frame_num;
                        d->prev_frame_num_offset = frame_num_offset;
                    }
                    poc = computed_poc;
                } else {
                    parses_ok = 0;
                }
            }
        }
    }

    if (!seen_vcl) return 0;
    if (!parses_ok && d->use_poc) {
        /* Maintain decode-order fallback. Pending array stays in arrival order. */
        d->use_poc = 0;
    }
    if (!dec_pend_push(d, pts_us, poc, gop_to_use)) {
        bsc_errf("decoder: out of memory tracking PTS");
        return -1;
    }
    return 1;
}

static int emit_h264_frame(BscDec *d, unsigned char **pData, SBufferInfo *info)
{
    int width, height, stride_y, stride_uv;
    int64_t pts;
    uint8_t *out;
    if (info->iBufferStatus != 1) return 0;
    pts = dec_pend_pop(d, d->last_pts_us);
    d->last_pts_us = pts;
    if (d->target_enabled) {
        if (d->target_matched) {
            d->target_dropped_after = 1;
            return 1;
        }
        if (pts != d->target_pts_us) return 1;
        d->target_matched = 1;
    }
    width = info->UsrData.sSystemBuffer.iWidth;
    height = info->UsrData.sSystemBuffer.iHeight;
    if (width <= 0 || height <= 0 || width > BSC_MAX_DIM || height > BSC_MAX_DIM) {
        bsc_errf("OpenH264 returned invalid dimensions %dx%d", width, height);
        return -1;
    }
    if (!pData[0]) {
        bsc_set_error("OpenH264 returned null Y plane");
        return -1;
    }
    stride_y = info->UsrData.sSystemBuffer.iStride[0];
    stride_uv = info->UsrData.sSystemBuffer.iStride[1];
    if (stride_y <= 0) stride_y = width;
    if (stride_uv <= 0) stride_uv = (width + 1) / 2;
    if (!pData[1] || !pData[2]) {
        bsc_set_error("OpenH264 returned null chroma plane");
        return -1;
    }
    if (d->scale_w > 0 && d->scale_h > 0) {
        if (!dec_queue_alloc_frame(d, d->scale_w, d->scale_h, pts, &out)) {
            bsc_set_error("decoder output queue full or out of memory");
            return -1;
        }
        i420_to_rgba_scaled(pData[0], stride_y, pData[1], stride_uv,
                            pData[2], stride_uv, width, height,
                            d->scale_w, d->scale_h, out);
    } else {
        if (!dec_queue_alloc_frame(d, width, height, pts, &out)) {
            bsc_set_error("decoder output queue full or out of memory");
            return -1;
        }
        i420_to_rgba(pData[0], stride_y, pData[1], stride_uv, pData[2], stride_uv,
                     width, height, out);
    }
    return 1;
}

static int emit_hevc_frame(BscDec *d, const struct de265_image *img)
{
    int width = de265_get_image_width(img, 0);
    int height = de265_get_image_height(img, 0);
    int sy = 0, su = 0, sv = 0;
    const uint8_t *py, *pu, *pv;
    int64_t pts;
    uint8_t *out;
    if (width <= 0 || height <= 0 || width > BSC_MAX_DIM || height > BSC_MAX_DIM) {
        bsc_errf("libde265 returned invalid dimensions %dx%d", width, height);
        return -1;
    }
    if (de265_get_chroma_format(img) != de265_chroma_420) {
        bsc_set_error("libde265: only 4:2:0 HEVC is supported");
        return -1;
    }
    if (de265_get_bits_per_pixel(img, 0) != 8) {
        bsc_set_error("libde265: only 8-bit HEVC is supported");
        return -1;
    }
    py = de265_get_image_plane(img, 0, &sy);
    pu = de265_get_image_plane(img, 1, &su);
    pv = de265_get_image_plane(img, 2, &sv);
    if (!py || !pu || !pv || sy <= 0 || su <= 0 || sv <= 0) {
        bsc_set_error("libde265 returned invalid image planes");
        return -1;
    }
    pts = (int64_t)de265_get_image_PTS(img);
    if (d->target_enabled) {
        if (d->target_matched) {
            d->target_dropped_after = 1;
            return 1;
        }
        if (pts != d->target_pts_us) return 1;
        d->target_matched = 1;
    }
    if (d->scale_w > 0 && d->scale_h > 0) {
        if (!dec_queue_alloc_frame(d, d->scale_w, d->scale_h, pts, &out)) {
            bsc_set_error("decoder output queue full or out of memory");
            return -1;
        }
        i420_to_rgba_scaled(py, sy, pu, su, pv, sv, width, height,
                            d->scale_w, d->scale_h, out);
    } else {
        if (!dec_queue_alloc_frame(d, width, height, pts, &out)) {
            bsc_set_error("decoder output queue full or out of memory");
            return -1;
        }
        i420_to_rgba(py, sy, pu, su, pv, sv, width, height, out);
    }
    return 1;
}

/* ------------------------------------------------------------------ */
/* Video decoder open/close/init                                      */
/* ------------------------------------------------------------------ */

static int h264_dec_init(BscDec *d)
{
    SDecodingParam param;
    long ret;
    int trace = WELS_LOG_QUIET;
    d->svc = NULL;
    ret = WelsCreateDecoder(&d->svc);
    if (ret != 0 || !d->svc) {
        bsc_errf("OpenH264: WelsCreateDecoder failed (%ld)", ret);
        d->svc = NULL;
        return -1;
    }
    memset(&param, 0, sizeof(param));
    param.sVideoProperty.size = sizeof(param.sVideoProperty);
    param.sVideoProperty.eVideoBsType = VIDEO_BITSTREAM_AVC;
    param.uiTargetDqLayer = 0xff;
    param.eEcActiveIdc = ERROR_CON_SLICE_COPY;
    param.bParseOnly = false;
    ret = (*d->svc)->Initialize(d->svc, &param);
    if (ret != 0) {
        bsc_errf("OpenH264: decoder Initialize failed (%ld)", ret);
        WelsDestroyDecoder(d->svc);
        d->svc = NULL;
        return -1;
    }
    (void)(*d->svc)->SetOption(d->svc, DECODER_OPTION_TRACE_LEVEL, &trace);
    return 0;
}

static void h264_dec_destroy(BscDec *d)
{
    if (d->svc) {
        (*d->svc)->Uninitialize(d->svc);
        WelsDestroyDecoder(d->svc);
        d->svc = NULL;
    }
}

static int hevc_dec_init(BscDec *d)
{
    d->hevc = de265_new_decoder();
    if (!d->hevc) {
        bsc_set_error("libde265: de265_new_decoder failed");
        return -1;
    }
    de265_set_parameter_bool(d->hevc, DE265_DECODER_PARAM_DISABLE_DEBLOCKING, 0);
    {
        int accel = de265_acceleration_AUTO;
        de265_set_parameter_int(d->hevc, DE265_DECODER_PARAM_ACCELERATION_CODE, accel);
    }
    return 0;
}

static void hevc_dec_destroy(BscDec *d)
{
    if (d->hevc) {
        de265_free_decoder(d->hevc);
        d->hevc = NULL;
    }
}

uint64_t bsc_dec_open(int32_t codec)
{
    BscDec *d;
    if (codec != BSC_CODEC_H264 && codec != BSC_CODEC_H265) {
        bsc_errf("decoder: unsupported codec %d", (int)codec);
        return 0;
    }
    d = (BscDec *)calloc(1, sizeof(BscDec));
    if (!d) {
        bsc_set_error("decoder: out of memory");
        return 0;
    }
    d->magic = BSC_MAGIC_DEC;
    d->codec = (int)codec;
    d->use_poc = 1;
    d->gop = 0;
    d->prev_poc_msb = 0;
    d->prev_poc_lsb = 0;
    d->prev_frame_num = 0;
    d->prev_frame_num_offset = 0;
    d->target_enabled = 0;
    d->target_matched = 0;
    d->target_dropped_after = 0;
    d->target_pts_us = 0;
    d->scale_w = 0;
    d->scale_h = 0;
    if (codec == BSC_CODEC_H264) {
        if (h264_dec_init(d) != 0) {
            free(d);
            return 0;
        }
    } else {
        if (hevc_dec_init(d) != 0) {
            free(d);
            return 0;
        }
    }
    return (uint64_t)(uintptr_t)d;
}

void bsc_dec_close(uint64_t h)
{
    BscDec *d = (BscDec *)bsc_handle_ptr(h, BSC_MAGIC_DEC, "bsc_dec_close");
    if (!d) return;
    dec_queue_clear(d);
    free(d->frames);
    free(d->pend);
    h264_dec_destroy(d);
    hevc_dec_destroy(d);
    d->magic = 0;
    free(d);
}

void bsc_dec_reset(uint64_t h)
{
    BscDec *d = (BscDec *)bsc_handle_ptr(h, BSC_MAGIC_DEC, "bsc_dec_reset");
    if (!d) return;
    dec_queue_clear(d);
    dec_pend_clear(d);
    d->target_enabled = 0;
    d->target_matched = 0;
    d->target_dropped_after = 0;
    d->scale_w = 0;
    d->scale_h = 0;
    if (d->codec == BSC_CODEC_H264) {
        h264_dec_destroy(d);
        if (h264_dec_init(d) != 0) return;
        memset(d->sps, 0, sizeof(d->sps));
        memset(d->pps, 0, sizeof(d->pps));
        d->use_poc = 1;
        d->gop = 0;
        d->prev_poc_msb = 0;
        d->prev_poc_lsb = 0;
        d->prev_frame_num = 0;
        d->prev_frame_num_offset = 0;
        d->last_pts_us = 0;
    } else {
        hevc_dec_destroy(d);
        if (hevc_dec_init(d) != 0) return;
    }
}

/* ------------------------------------------------------------------ */
/* Video decoder push/flush/peek/take                                 */
/* ------------------------------------------------------------------ */

void bsc_dec_set_target(uint64_t h, int64_t target_pts_us)
{
    BscDec *d = (BscDec *)bsc_handle_ptr(h, BSC_MAGIC_DEC, "bsc_dec_set_target");
    if (!d) return;
    d->target_enabled = 1;
    d->target_matched = 0;
    d->target_dropped_after = 0;
    d->target_pts_us = target_pts_us;
}

void bsc_dec_clear_target(uint64_t h)
{
    BscDec *d = (BscDec *)bsc_handle_ptr(h, BSC_MAGIC_DEC, "bsc_dec_clear_target");
    if (!d) return;
    d->target_enabled = 0;
    d->target_matched = 0;
    d->target_dropped_after = 0;
}

int32_t bsc_dec_target_dropped_after(uint64_t h)
{
    BscDec *d = (BscDec *)bsc_handle_ptr(h, BSC_MAGIC_DEC, "bsc_dec_target_dropped_after");
    if (!d) return -1;
    return d->target_dropped_after;
}

void bsc_dec_set_scale(uint64_t h, int32_t out_w, int32_t out_h)
{
    BscDec *d = (BscDec *)bsc_handle_ptr(h, BSC_MAGIC_DEC, "bsc_dec_set_scale");
    if (!d) return;
    if (out_w > 0 && out_h > 0 && out_w <= BSC_MAX_DIM && out_h <= BSC_MAX_DIM) {
        d->scale_w = out_w;
        d->scale_h = out_h;
    } else {
        d->scale_w = 0;
        d->scale_h = 0;
    }
}

/* Pull every picture currently in libde265's output queue. */
static int hevc_pull_pictures(BscDec *d, int *out_got)
{
    const struct de265_image *img;
    int got = 0;
    while ((img = de265_get_next_picture(d->hevc)) != NULL) {
        int r;
        got = 1;
        /* de265_get_next_picture removes the picture from the output queue
         * (and calls de265_release_next_picture internally). Do not call
         * release again here: that would drop another queued picture. */
        r = emit_hevc_frame(d, img);
        if (r < 0) return -1;
    }
    if (out_got) *out_got = got;
    return 0;
}

/* Process all NALs passed in one push. We deliberately stop once the
 * pushed NALs have been consumed instead of continuing to call
 * de265_decode() with an empty queue: libde265 treats "queue empty &&
 * end_of_frame && no image units" as a request to flush its reorder
 * buffer, which would defeat B-frame reordering on every push. Buffered
 * pictures stay in libde265's DPB reorder queue until it overflows or
 * bsc_dec_flush() drains it. */
static int hevc_process_push(BscDec *d)
{
    int guard = 0;
    while (de265_get_number_of_NAL_units_pending(d->hevc) > 0) {
        int more = 0;
        int got_picture = 0;
        de265_error err = de265_decode(d->hevc, &more);
        if (hevc_pull_pictures(d, &got_picture) != 0) return -1;
        if (err == DE265_OK) {
            /* keep consuming pending NALs */
        } else if (err == DE265_ERROR_WAITING_FOR_INPUT_DATA) {
            break;
        } else if (err == DE265_ERROR_IMAGE_BUFFER_FULL) {
            if (!got_picture) break;
        } else if ((int)err > 0 && (int)err < 1000) {
            bsc_errf("libde265 decode error: %s (%d)", de265_get_error_text(err), (int)err);
            return -1;
        } else {
            (void)de265_get_warning(d->hevc);
        }
        if (++guard > 4096) break;
    }
    /* In case a picture became ready without consuming another NAL. */
    if (hevc_pull_pictures(d, NULL) != 0) return -1;
    return 0;
}

/* At EOF: flush pending input, decode anything left, and force the DPB
 * reorder buffer to emit all held pictures in POC (display) order. */
static int hevc_process_flush(BscDec *d)
{
    int guard = 0;
    de265_error ferr = de265_flush_data(d->hevc);
    if ((int)ferr > 0 && (int)ferr < 1000) {
        bsc_errf("libde265 flush_data error: %s (%d)", de265_get_error_text(ferr), (int)ferr);
        return -1;
    }
    for (;;) {
        int more = 0;
        int got_picture = 0;
        de265_error err = de265_decode(d->hevc, &more);
        if (hevc_pull_pictures(d, &got_picture) != 0) return -1;
        if (err == DE265_OK) {
            if (!more && !got_picture) break;
        } else if (err == DE265_ERROR_WAITING_FOR_INPUT_DATA) {
            break;
        } else if (err == DE265_ERROR_IMAGE_BUFFER_FULL) {
            if (!got_picture) break;
        } else if ((int)err > 0 && (int)err < 1000) {
            bsc_errf("libde265 decode error: %s (%d)", de265_get_error_text(err), (int)err);
            return -1;
        } else {
            (void)de265_get_warning(d->hevc);
            if (!more && !got_picture) break;
        }
        if (++guard > 4096) break;
    }
    return 0;
}

int32_t bsc_dec_push(uint64_t h, const uint8_t *data, uint64_t len, int64_t pts_us)
{
    BscDec *d = (BscDec *)bsc_handle_ptr(h, BSC_MAGIC_DEC, "bsc_dec_push");
    if (!d) return -1;
    if (!data || len == 0) {
        bsc_set_error("bsc_dec_push: empty input");
        return -1;
    }
    if (d->codec == BSC_CODEC_H264) {
        int has_vcl = 0;
        unsigned char *pData[3] = {NULL, NULL, NULL};
        SBufferInfo info;
        DECODING_STATE st;
        if (len > (uint64_t)INT_MAX) {
            bsc_set_error("bsc_dec_push: access unit too large");
            return -1;
        }
        if (h264_parse_au_poc(d, data, (size_t)len, pts_us, &has_vcl) < 0) return -1;
        memset(&info, 0, sizeof(info));
        memset(pData, 0, sizeof(pData));
        st = (*d->svc)->DecodeFrameNoDelay(d->svc, data, (int)len, pData, &info);
        if (st & (dsInvalidArgument | dsInitialOptExpected | dsOutOfMemory | dsDstBufNeedExpan)) {
            bsc_errf("OpenH264 DecodeFrameNoDelay failed: state=0x%x", (unsigned)st);
            if (has_vcl && d->pend_count > 0) d->pend_count--;
            return -1;
        }
        if (info.iBufferStatus == 1) {
            if (emit_h264_frame(d, pData, &info) < 0) return -1;
        }
        return 0;
    } else {
        de265_error err;
        if (len > (uint64_t)INT_MAX) {
            bsc_set_error("bsc_dec_push: access unit too large");
            return -1;
        }
        err = de265_push_data(d->hevc, data, (int)len, (de265_PTS)pts_us, NULL);
        if ((int)err > 0 && (int)err < 1000) {
            bsc_errf("libde265 push_data error: %s (%d)", de265_get_error_text(err), (int)err);
            return -1;
        }
        de265_push_end_of_frame(d->hevc);
        if (hevc_process_push(d) != 0) return -1;
        return 0;
    }
}

int32_t bsc_dec_flush(uint64_t h)
{
    BscDec *d = (BscDec *)bsc_handle_ptr(h, BSC_MAGIC_DEC, "bsc_dec_flush");
    if (!d) return -1;
    if (d->codec == BSC_CODEC_H264) {
        int end_of_stream = 1;
        int pending = 0;
        int i;
        int guard;
        (void)(*d->svc)->SetOption(d->svc, DECODER_OPTION_END_OF_STREAM, &end_of_stream);
        (void)(*d->svc)->GetOption(d->svc, DECODER_OPTION_NUM_OF_FRAMES_REMAINING_IN_BUFFER, &pending);
        if (pending < 0 || pending > 512) pending = 0;
        guard = pending + 32;
        for (i = 0; i < guard; i++) {
            unsigned char *pData[3] = {NULL, NULL, NULL};
            SBufferInfo info;
            DECODING_STATE st;
            memset(&info, 0, sizeof(info));
            st = (*d->svc)->FlushFrame(d->svc, pData, &info);
            if (st & (dsInvalidArgument | dsInitialOptExpected | dsOutOfMemory | dsDstBufNeedExpan)) {
                bsc_errf("OpenH264 FlushFrame failed: state=0x%x", (unsigned)st);
                return -1;
            }
            if (info.iBufferStatus == 1) {
                if (emit_h264_frame(d, pData, &info) < 0) return -1;
            } else {
                break;
            }
        }
        dec_pend_clear(d);
        return 0;
    } else {
        if (hevc_process_flush(d) != 0) return -1;
        return 0;
    }
}

int32_t bsc_dec_peek(uint64_t h, int64_t *out_w, int64_t *out_h, int64_t *out_pts_us)
{
    BscDec *d = (BscDec *)bsc_handle_ptr(h, BSC_MAGIC_DEC, "bsc_dec_peek");
    BscFrame *f;
    if (!d) return 0;
    if (d->q_count == 0) return 0;
    f = &d->frames[d->q_head];
    if (out_w) *out_w = f->w;
    if (out_h) *out_h = f->h;
    if (out_pts_us) *out_pts_us = f->pts_us;
    return 1;
}

int32_t bsc_dec_take(uint64_t h, uint8_t *out_rgba, uint64_t cap)
{
    BscDec *d = (BscDec *)bsc_handle_ptr(h, BSC_MAGIC_DEC, "bsc_dec_take");
    BscFrame *f;
    size_t bytes;
    if (!d) return -1;
    if (d->q_count == 0) {
        bsc_set_error("bsc_dec_take: queue empty");
        return -1;
    }
    f = &d->frames[d->q_head];
    bytes = (size_t)f->w * (size_t)f->h * 4;
    if (!out_rgba || cap < bytes) {
        bsc_errf("bsc_dec_take: output buffer too small (need %zu, got %llu)",
                 bytes, (unsigned long long)cap);
        return -1;
    }
    if (bytes > (size_t)INT32_MAX) {
        bsc_set_error("bsc_dec_take: frame too large for int32 return");
        return -1;
    }
    memcpy(out_rgba, f->rgba, bytes);
    dec_queue_pop(d);
    return (int32_t)bytes;
}

/* ------------------------------------------------------------------ */
/* Video encoders                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *data;
    size_t size;
    int64_t pts_us;
    int key;
} BscPacket;

typedef struct {
    uint32_t magic;
    int codec;
    int64_t width;
    int64_t height;
    int64_t fps_num;
    int64_t fps_den;
    int64_t bitrate_kbps;

    x264_t *x264;
    x264_param_t x264_param;
    int x264_param_inited;

    x265_encoder *x265;
    x265_param *x265_param;
    x265_picture *x265_pic_in;
    x265_picture *x265_pic_out;

    uint8_t *yuv; /* I420 contiguous: Y (w*h), U (w/2*h/2), V (w/2*h/2) */
    size_t yuv_size;

    uint8_t *params;
    size_t params_len;
    int params_ready;

    BscPacket *pkts;
    size_t p_head;
    size_t p_count;
    size_t p_cap;
    size_t p_bytes;
    int flushed;
} BscEnc;

static int enc_queue_push(BscEnc *e, const uint8_t *data, size_t size,
                          int64_t pts_us, int key)
{
    uint8_t *copy;
    BscPacket *p;
    if (size == 0) return 0;
    if (e->p_count >= BSC_ENC_MAX_QUEUE_PACKETS ||
        size > BSC_ENC_MAX_QUEUE_BYTES ||
        e->p_bytes > BSC_ENC_MAX_QUEUE_BYTES - size) {
        bsc_set_error("encoder: packet queue limit exceeded");
        return -1;
    }
    if (e->p_head > 0 && e->p_head + e->p_count + 1 > e->p_cap) {
        memmove(e->pkts, e->pkts + e->p_head, e->p_count * sizeof(BscPacket));
        e->p_head = 0;
    }
    if (e->p_head + e->p_count + 1 > e->p_cap) {
        size_t cap = e->p_cap ? e->p_cap * 2 : 16;
        BscPacket *np;
        while (cap < e->p_head + e->p_count + 1) cap *= 2;
        np = (BscPacket *)realloc(e->pkts, cap * sizeof(BscPacket));
        if (!np) {
            bsc_set_error("encoder: out of memory");
            return -1;
        }
        e->pkts = np;
        e->p_cap = cap;
    }
    copy = (uint8_t *)malloc(size);
    if (!copy) {
        bsc_set_error("encoder: out of memory");
        return -1;
    }
    memcpy(copy, data, size);
    p = &e->pkts[e->p_head + e->p_count];
    p->data = copy;
    p->size = size;
    p->pts_us = pts_us;
    p->key = key ? 1 : 0;
    e->p_count++;
    e->p_bytes += size;
    return 0;
}

static void enc_queue_clear(BscEnc *e)
{
    while (e->p_count > 0) {
        free(e->pkts[e->p_head].data);
        e->pkts[e->p_head].data = NULL;
        e->p_head++;
        e->p_count--;
    }
    e->p_head = 0;
    e->p_bytes = 0;
}

static int enc_append_annexb_nal(BscBuf *b, const uint8_t *nal, size_t nlen)
{
    static const uint8_t sc[4] = {0, 0, 0, 1};
    if (!buf_append(b, sc, 4)) return 0;
    if (!buf_append(b, nal, nlen)) return 0;
    return 1;
}

static int enc_append_avcc_nal(BscBuf *b, const uint8_t *nal, size_t nlen)
{
    if (nlen > 0xffffffffu) return 0;
    if (!buf_append_be32(b, (uint32_t)nlen)) return 0;
    if (!buf_append(b, nal, nlen)) return 0;
    return 1;
}

/* ------------------------------------------------------------------ */
/* x264                                                               */
/* ------------------------------------------------------------------ */

static int x264_collect_headers(BscEnc *e)
{
    x264_nal_t *nals = NULL;
    int i_nal = 0;
    int i;
    BscBuf b;
    memset(&b, 0, sizeof(b));
    if (x264_encoder_headers(e->x264, &nals, &i_nal) < 0) {
        bsc_set_error("x264: x264_encoder_headers failed");
        return -1;
    }
    for (i = 0; i < i_nal; i++) {
        int type = nals[i].i_type;
        const uint8_t *nal;
        size_t nlen;
        if (type != NAL_SPS && type != NAL_PPS) continue;
        strip_nal_prefix(nals[i].p_payload, (size_t)nals[i].i_payload, &nal, &nlen);
        if (nlen == 0) continue;
        if (!enc_append_annexb_nal(&b, nal, nlen)) {
            buf_free(&b);
            bsc_set_error("x264: out of memory collecting headers");
            return -1;
        }
    }
    free(e->params);
    e->params = b.data;
    e->params_len = b.len;
    e->params_ready = (b.len > 0);
    return 0;
}

static int x264_packet_from_nals(BscEnc *e, x264_nal_t *nals, int i_nal,
                                 int64_t pts_us, int key)
{
    BscBuf b;
    int i;
    memset(&b, 0, sizeof(b));
    for (i = 0; i < i_nal; i++) {
        int type = nals[i].i_type;
        const uint8_t *nal;
        size_t nlen;
        if (type == NAL_SEI || type == NAL_SPS || type == NAL_PPS || type == NAL_AUD) {
            continue;
        }
        strip_nal_prefix(nals[i].p_payload, (size_t)nals[i].i_payload, &nal, &nlen);
        if (nlen == 0) continue;
        if (!enc_append_avcc_nal(&b, nal, nlen)) {
            buf_free(&b);
            bsc_set_error("x264: out of memory building packet");
            return -1;
        }
    }
    if (b.len > 0) {
        int r = enc_queue_push(e, b.data, b.len, pts_us, key);
        buf_free(&b);
        return r;
    }
    buf_free(&b);
    return 0;
}

static int enc_open_x264(BscEnc *e)
{
    x264_param_t *p = &e->x264_param;
    x264_t *h;
    int keyint;
    double fps = (double)e->fps_num / (double)e->fps_den;
    if (x264_param_default_preset(p, "veryfast", "zerolatency") < 0) {
        x264_param_default(p);
    }
    e->x264_param_inited = 1;
    p->i_width = (int)e->width;
    p->i_height = (int)e->height;
    p->i_csp = X264_CSP_I420;
    p->i_threads = 1;
    p->i_fps_num = (uint32_t)e->fps_num;
    p->i_fps_den = (uint32_t)e->fps_den;
    p->i_timebase_num = (uint32_t)e->fps_den;
    p->i_timebase_den = (uint32_t)e->fps_num;
    p->b_vfr_input = 0;
    keyint = (int)(fps * 2.0 + 0.5);
    if (keyint < 1) keyint = 1;
    p->i_keyint_max = keyint;
    p->i_keyint_min = keyint;
    p->i_bframe = 0;
    p->b_open_gop = 0;
    p->b_annexb = 1;
    p->b_repeat_headers = 1;
    p->b_aud = 0;
    p->i_log_level = X264_LOG_ERROR;
    p->rc.i_rc_method = X264_RC_CRF;
    p->rc.f_rf_constant = 21.0f;
    if (e->bitrate_kbps > 0) {
        int br = (int)e->bitrate_kbps;
        if (br < 1) br = 1;
        p->rc.i_vbv_max_bitrate = br;
        p->rc.i_vbv_buffer_size = br;
        p->rc.f_vbv_buffer_init = 0.9f;
    }
    h = x264_encoder_open(p);
    if (!h) {
        bsc_set_error("x264: x264_encoder_open failed");
        return -1;
    }
    e->x264 = h;
    if (x264_collect_headers(e) != 0) return -1;
    return 0;
}

static int enc_push_x264(BscEnc *e, const uint8_t *rgba, int64_t pts_us)
{
    x264_picture_t pic_in, pic_out;
    x264_nal_t *nals = NULL;
    int i_nal = 0;
    int ret;
    int64_t cw = e->width / 2;
    int64_t ch = e->height / 2;
    size_t y_size = (size_t)e->width * (size_t)e->height;
    size_t c_size = (size_t)cw * (size_t)ch;
    uint8_t *yp = e->yuv;
    uint8_t *up = e->yuv + y_size;
    uint8_t *vp = up + c_size;

    rgba_to_i420(rgba, (int)e->width, (int)e->height,
                 yp, (int)e->width, up, (int)cw, vp, (int)cw);

    x264_picture_init(&pic_in);
    x264_picture_init(&pic_out);
    pic_in.img.i_csp = X264_CSP_I420;
    pic_in.img.i_plane = 3;
    pic_in.img.i_stride[0] = (int)e->width;
    pic_in.img.i_stride[1] = (int)cw;
    pic_in.img.i_stride[2] = (int)cw;
    pic_in.img.plane[0] = yp;
    pic_in.img.plane[1] = up;
    pic_in.img.plane[2] = vp;
    pic_in.i_pts = pts_us;
    pic_in.i_type = X264_TYPE_AUTO;

    ret = x264_encoder_encode(e->x264, &nals, &i_nal, &pic_in, &pic_out);
    if (ret < 0) {
        bsc_set_error("x264: x264_encoder_encode failed");
        return -1;
    }
    if (ret > 0) {
        if (x264_packet_from_nals(e, nals, i_nal, (int64_t)pic_out.i_pts,
                                  pic_out.b_keyframe) != 0) {
            return -1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* x265                                                               */
/* ------------------------------------------------------------------ */

static int x265_collect_headers(BscEnc *e)
{
    x265_nal *nals = NULL;
    uint32_t i_nal = 0;
    uint32_t i;
    int ret;
    BscBuf b;
    memset(&b, 0, sizeof(b));
    ret = x265_encoder_headers(e->x265, &nals, &i_nal);
    if (ret < 0) {
        bsc_errf("x265: x265_encoder_headers failed (%d)", ret);
        return -1;
    }
    for (i = 0; i < i_nal; i++) {
        const uint8_t *nal;
        size_t nlen;
        int type;
        strip_nal_prefix(nals[i].payload, (size_t)nals[i].sizeBytes, &nal, &nlen);
        if (nlen < 2) continue;
        type = (nal[0] >> 1) & 0x3f;
        if (type != 32 && type != 33 && type != 34) continue;
        if (!enc_append_annexb_nal(&b, nal, nlen)) {
            buf_free(&b);
            bsc_set_error("x265: out of memory collecting headers");
            return -1;
        }
    }
    free(e->params);
    e->params = b.data;
    e->params_len = b.len;
    e->params_ready = (b.len > 0);
    return 0;
}

static int x265_nals_have_irap(x265_nal *nals, uint32_t i_nal)
{
    uint32_t i;
    for (i = 0; i < i_nal; i++) {
        const uint8_t *nal;
        size_t nlen;
        int type;
        strip_nal_prefix(nals[i].payload, (size_t)nals[i].sizeBytes, &nal, &nlen);
        if (nlen < 2) continue;
        type = (nal[0] >> 1) & 0x3f;
        if (type >= 16 && type <= 23) return 1;
    }
    return 0;
}

static int x265_packet_from_nals(BscEnc *e, x265_nal *nals, uint32_t i_nal,
                                 int64_t pts_us, int key)
{
    BscBuf b;
    uint32_t i;
    memset(&b, 0, sizeof(b));
    for (i = 0; i < i_nal; i++) {
        const uint8_t *nal;
        size_t nlen;
        int type;
        strip_nal_prefix(nals[i].payload, (size_t)nals[i].sizeBytes, &nal, &nlen);
        if (nlen < 2) continue;
        type = (nal[0] >> 1) & 0x3f;
        /* Strip VPS/SPS/PPS/AUD/prefix-SEI from MP4 samples; avcC/hvcC carries
         * parameter sets. Keep VCL NALs (0..31) and other data NALs. */
        if (type == 32 || type == 33 || type == 34 || type == 35 || type == 39) {
            continue;
        }
        if (!enc_append_avcc_nal(&b, nal, nlen)) {
            buf_free(&b);
            bsc_set_error("x265: out of memory building packet");
            return -1;
        }
    }
    if (b.len > 0) {
        int r = enc_queue_push(e, b.data, b.len, pts_us, key);
        buf_free(&b);
        return r;
    }
    buf_free(&b);
    return 0;
}

static int enc_open_x265(BscEnc *e)
{
    x265_param *p;
    double fps = (double)e->fps_num / (double)e->fps_den;
    int keyint = (int)(fps * 2.0 + 0.5);
    if (keyint < 1) keyint = 1;

    p = x265_param_alloc();
    if (!p) {
        bsc_set_error("x265: x265_param_alloc failed");
        return -1;
    }
    e->x265_param = p;
    if (x265_param_default_preset(p, "ultrafast", "zerolatency") < 0) {
        x265_param_default(p);
    }
    p->internalCsp = X265_CSP_I420;
    p->sourceWidth = (int)e->width;
    p->sourceHeight = (int)e->height;
    p->fpsNum = (uint32_t)e->fps_num;
    p->fpsDenom = (uint32_t)e->fps_den;
    p->logLevel = X265_LOG_ERROR;
    p->bRepeatHeaders = 1;
    p->bAnnexB = 1;
    p->bEnableAccessUnitDelimiters = 0;
    p->bEmitInfoSEI = 0;
    p->bOpenGOP = 0;
    p->keyframeMax = keyint;
    p->keyframeMin = keyint;
    p->bframes = 0;
    p->bFrameAdaptive = 0;
    p->bBPyramid = 0;
    p->lookaheadDepth = 0;
    p->rc.rateControlMode = X265_RC_CRF;
    p->rc.rfConstant = 26.0;
    if (e->bitrate_kbps > 0) {
        int br = (int)e->bitrate_kbps;
        if (br < 1) br = 1;
        p->rc.vbvMaxBitrate = br;
        p->rc.vbvBufferSize = br;
    }
    if (x265_param_apply_profile(p, "main") < 0) {
        bsc_set_error("x265: x265_param_apply_profile(main) failed");
        return -1;
    }
    e->x265 = x265_encoder_open(p);
    if (!e->x265) {
        bsc_set_error("x265: x265_encoder_open failed");
        return -1;
    }
    e->x265_pic_in = x265_picture_alloc();
    e->x265_pic_out = x265_picture_alloc();
    if (!e->x265_pic_in || !e->x265_pic_out) {
        bsc_set_error("x265: x265_picture_alloc failed");
        return -1;
    }
    if (x265_collect_headers(e) != 0) return -1;
    return 0;
}

static int enc_push_x265(BscEnc *e, const uint8_t *rgba, int64_t pts_us)
{
    x265_nal *nals = NULL;
    uint32_t i_nal = 0;
    int ret;
    int key;
    int64_t cw = e->width / 2;
    int64_t ch = e->height / 2;
    size_t y_size = (size_t)e->width * (size_t)e->height;
    size_t c_size = (size_t)cw * (size_t)ch;
    uint8_t *yp = e->yuv;
    uint8_t *up = e->yuv + y_size;
    uint8_t *vp = up + c_size;

    rgba_to_i420(rgba, (int)e->width, (int)e->height,
                 yp, (int)e->width, up, (int)cw, vp, (int)cw);

    x265_picture_init(e->x265_param, e->x265_pic_in);
    e->x265_pic_in->planes[0] = yp;
    e->x265_pic_in->planes[1] = up;
    e->x265_pic_in->planes[2] = vp;
    e->x265_pic_in->stride[0] = (int)e->width;
    e->x265_pic_in->stride[1] = (int)cw;
    e->x265_pic_in->stride[2] = (int)cw;
    e->x265_pic_in->bitDepth = 8;
    e->x265_pic_in->colorSpace = X265_CSP_I420;
    e->x265_pic_in->sliceType = X265_TYPE_AUTO;
    e->x265_pic_in->pts = pts_us;

    ret = x265_encoder_encode(e->x265, &nals, &i_nal, e->x265_pic_in, e->x265_pic_out);
    if (ret < 0) {
        bsc_errf("x265: x265_encoder_encode failed (%d)", ret);
        return -1;
    }
    if (ret > 0) {
        /* x265 3.5 has no pic_out.bKeyframe field; pic_out.sliceType
         * (IDR/I) and/or presence of an IRAP NAL (types 16..23) identify
         * keyframes. */
        key = IS_X265_TYPE_I(e->x265_pic_out->sliceType) ||
              IS_X265_TYPE_I((int)e->x265_pic_out->frameData.sliceType) ||
              x265_nals_have_irap(nals, i_nal);
        if (x265_packet_from_nals(e, nals, i_nal,
                                  (int64_t)e->x265_pic_out->pts, key) != 0) {
            return -1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* Video encoder public API                                           */
/* ------------------------------------------------------------------ */

uint64_t bsc_enc_open(int32_t codec, int64_t width, int64_t height,
                      int64_t fps_num, int64_t fps_den, int64_t bitrate_kbps)
{
    BscEnc *e;
    size_t y_size, c_size;
    if (codec != BSC_CODEC_H264 && codec != BSC_CODEC_H265) {
        bsc_errf("encoder: unsupported codec %d", (int)codec);
        return 0;
    }
    if (width < 16 || height < 16 || width > BSC_MAX_DIM || height > BSC_MAX_DIM ||
        (width & 1) != 0 || (height & 1) != 0) {
        bsc_errf("encoder: invalid dimensions %lldx%lld (even, 16..%d required)",
                 (long long)width, (long long)height, BSC_MAX_DIM);
        return 0;
    }
    if (fps_num <= 0 || fps_den <= 0 ||
        fps_num > 0xFFFFFFFFLL || fps_den > 0xFFFFFFFFLL) {
        bsc_errf("encoder: invalid frame rate %lld/%lld",
                 (long long)fps_num, (long long)fps_den);
        return 0;
    }
    {
        int64_t a = fps_num;
        int64_t b = fps_den;
        while (b != 0) {
            int64_t t = a % b;
            a = b;
            b = t;
        }
        if (a > 1) {
            fps_num /= a;
            fps_den /= a;
        }
    }
    if (bitrate_kbps < 0 || bitrate_kbps > 1000000) {
        bsc_errf("encoder: invalid bitrate %lld kbps", (long long)bitrate_kbps);
        return 0;
    }
    e = (BscEnc *)calloc(1, sizeof(BscEnc));
    if (!e) {
        bsc_set_error("encoder: out of memory");
        return 0;
    }
    e->magic = BSC_MAGIC_ENC;
    e->codec = (int)codec;
    e->width = width;
    e->height = height;
    e->fps_num = fps_num;
    e->fps_den = fps_den;
    e->bitrate_kbps = bitrate_kbps;
    y_size = (size_t)width * (size_t)height;
    c_size = (size_t)(width / 2) * (size_t)(height / 2);
    e->yuv_size = y_size + 2 * c_size;
    e->yuv = (uint8_t *)malloc(e->yuv_size);
    if (!e->yuv) {
        bsc_set_error("encoder: out of memory");
        free(e);
        return 0;
    }
    if (codec == BSC_CODEC_H264) {
        if (enc_open_x264(e) != 0) {
            bsc_enc_close((uint64_t)(uintptr_t)e);
            return 0;
        }
    } else {
        if (enc_open_x265(e) != 0) {
            bsc_enc_close((uint64_t)(uintptr_t)e);
            return 0;
        }
    }
    return (uint64_t)(uintptr_t)e;
}

void bsc_enc_close(uint64_t h)
{
    BscEnc *e = (BscEnc *)bsc_handle_ptr(h, BSC_MAGIC_ENC, "bsc_enc_close");
    if (!e) return;
    if (e->x264) {
        x264_encoder_close(e->x264);
        e->x264 = NULL;
    }
    if (e->x265) {
        x265_encoder_close(e->x265);
        e->x265 = NULL;
    }
    if (e->x265_pic_in) {
        x265_picture_free(e->x265_pic_in);
        e->x265_pic_in = NULL;
    }
    if (e->x265_pic_out) {
        x265_picture_free(e->x265_pic_out);
        e->x265_pic_out = NULL;
    }
    if (e->x265_param) {
        x265_param_free(e->x265_param);
        e->x265_param = NULL;
    }
    enc_queue_clear(e);
    free(e->pkts);
    free(e->yuv);
    free(e->params);
    e->magic = 0;
    free(e);
}

int32_t bsc_enc_push(uint64_t h, const uint8_t *rgba, uint64_t len, int64_t pts_us)
{
    BscEnc *e = (BscEnc *)bsc_handle_ptr(h, BSC_MAGIC_ENC, "bsc_enc_push");
    size_t expected;
    if (!e) return -1;
    if (e->flushed) {
        bsc_set_error("bsc_enc_push: encoder already flushed");
        return -1;
    }
    if (!rgba) {
        bsc_set_error("bsc_enc_push: null frame buffer");
        return -1;
    }
    expected = (size_t)e->width * (size_t)e->height * 4;
    if (len != (uint64_t)expected) {
        bsc_errf("bsc_enc_push: expected %zu RGBA bytes, got %llu",
                 expected, (unsigned long long)len);
        return -1;
    }
    if (e->codec == BSC_CODEC_H264) {
        return enc_push_x264(e, rgba, pts_us);
    } else {
        return enc_push_x265(e, rgba, pts_us);
    }
}

int32_t bsc_enc_flush(uint64_t h)
{
    BscEnc *e = (BscEnc *)bsc_handle_ptr(h, BSC_MAGIC_ENC, "bsc_enc_flush");
    if (!e) return -1;
    if (e->flushed) return 0;
    if (e->codec == BSC_CODEC_H264) {
        int guard = 0;
        for (;;) {
            x264_picture_t pic_out;
            x264_nal_t *nals = NULL;
            int i_nal = 0;
            int ret;
            x264_picture_init(&pic_out);
            ret = x264_encoder_encode(e->x264, &nals, &i_nal, NULL, &pic_out);
            if (ret < 0) {
                bsc_set_error("x264: flush encode failed");
                return -1;
            }
            if (ret == 0) break;
            if (x264_packet_from_nals(e, nals, i_nal, (int64_t)pic_out.i_pts,
                                      pic_out.b_keyframe) != 0) {
                return -1;
            }
            if (++guard > 300) break;
        }
    } else {
        int guard = 0;
        for (;;) {
            x265_nal *nals = NULL;
            uint32_t i_nal = 0;
            int ret;
            int key;
            ret = x265_encoder_encode(e->x265, &nals, &i_nal, NULL, e->x265_pic_out);
            if (ret < 0) {
                bsc_errf("x265: flush encode failed (%d)", ret);
                return -1;
            }
            if (ret == 0) break;
            key = IS_X265_TYPE_I(e->x265_pic_out->sliceType) ||
                  IS_X265_TYPE_I((int)e->x265_pic_out->frameData.sliceType) ||
                  x265_nals_have_irap(nals, i_nal);
            if (x265_packet_from_nals(e, nals, i_nal,
                                      (int64_t)e->x265_pic_out->pts, key) != 0) {
                return -1;
            }
            if (++guard > 300) break;
        }
    }
    e->flushed = 1;
    return 0;
}

uint64_t bsc_enc_params_size(uint64_t h)
{
    BscEnc *e = (BscEnc *)bsc_handle_ptr(h, BSC_MAGIC_ENC, "bsc_enc_params_size");
    if (!e) return 0;
    if (!e->params_ready) return 0;
    return (uint64_t)e->params_len;
}

int32_t bsc_enc_copy_params(uint64_t h, uint8_t *out, uint64_t cap)
{
    BscEnc *e = (BscEnc *)bsc_handle_ptr(h, BSC_MAGIC_ENC, "bsc_enc_copy_params");
    if (!e) return -1;
    if (!e->params_ready || e->params_len == 0) return 0;
    if (e->params_len > (size_t)INT32_MAX) {
        bsc_set_error("bsc_enc_copy_params: params too large");
        return -1;
    }
    if (!out || cap < (uint64_t)e->params_len) {
        bsc_errf("bsc_enc_copy_params: buffer too small (need %zu, got %llu)",
                 e->params_len, (unsigned long long)cap);
        return -1;
    }
    memcpy(out, e->params, e->params_len);
    return (int32_t)e->params_len;
}

uint64_t bsc_enc_packet_count(uint64_t h)
{
    BscEnc *e = (BscEnc *)bsc_handle_ptr(h, BSC_MAGIC_ENC, "bsc_enc_packet_count");
    if (!e) return 0;
    return (uint64_t)e->p_count;
}

int32_t bsc_enc_peek_packet(uint64_t h, int64_t *out_pts_us, int32_t *out_key, int64_t *out_size)
{
    BscEnc *e = (BscEnc *)bsc_handle_ptr(h, BSC_MAGIC_ENC, "bsc_enc_peek_packet");
    BscPacket *p;
    if (!e) return 0;
    if (e->p_count == 0) return 0;
    p = &e->pkts[e->p_head];
    if (out_pts_us) *out_pts_us = p->pts_us;
    if (out_key) *out_key = p->key;
    if (out_size) *out_size = (int64_t)p->size;
    return 1;
}

int32_t bsc_enc_take_packet(uint64_t h, uint8_t *out, uint64_t cap)
{
    BscEnc *e = (BscEnc *)bsc_handle_ptr(h, BSC_MAGIC_ENC, "bsc_enc_take_packet");
    BscPacket *p;
    if (!e) return -1;
    if (e->p_count == 0) {
        bsc_set_error("bsc_enc_take_packet: queue empty");
        return -1;
    }
    p = &e->pkts[e->p_head];
    if (p->size > (size_t)INT32_MAX) {
        bsc_set_error("bsc_enc_take_packet: packet too large");
        return -1;
    }
    if (!out || cap < (uint64_t)p->size) {
        bsc_errf("bsc_enc_take_packet: buffer too small (need %zu, got %llu)",
                 p->size, (unsigned long long)cap);
        return -1;
    }
    memcpy(out, p->data, p->size);
    {
        int32_t n = (int32_t)p->size;
        e->p_bytes -= p->size;
        free(p->data);
        p->data = NULL;
        e->p_head++;
        e->p_count--;
        if (e->p_count == 0) e->p_head = 0;
        return n;
    }
}

/* ------------------------------------------------------------------ */
/* AAC decoder (fdk-aac)                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    uint32_t magic;
    HANDLE_AACDECODER dec;
    uint8_t *asc;
    size_t asc_len;
} BscAacDec;

static int aac_dec_configure(BscAacDec *d)
{
    UCHAR *conf[1];
    UINT conf_len[1];
    AAC_DECODER_ERROR err;
    d->dec = aacDecoder_Open(TT_MP4_RAW, 1);
    if (!d->dec) {
        bsc_set_error("fdk-aac: aacDecoder_Open failed");
        return -1;
    }
    conf[0] = (UCHAR *)d->asc;
    conf_len[0] = (UINT)d->asc_len;
    err = aacDecoder_ConfigRaw(d->dec, conf, conf_len);
    if (err != AAC_DEC_OK) {
        bsc_errf("fdk-aac: aacDecoder_ConfigRaw failed (0x%x)", (unsigned)err);
        aacDecoder_Close(d->dec);
        d->dec = NULL;
        return -1;
    }
    return 0;
}

uint64_t bsc_aac_dec_open(const uint8_t *asc, uint64_t asc_len)
{
    BscAacDec *d;
    if (!asc || asc_len == 0 || asc_len > 1024) {
        bsc_set_error("fdk-aac: invalid AudioSpecificConfig");
        return 0;
    }
    d = (BscAacDec *)calloc(1, sizeof(BscAacDec));
    if (!d) {
        bsc_set_error("fdk-aac: out of memory");
        return 0;
    }
    d->magic = BSC_MAGIC_ADEC;
    d->asc = (uint8_t *)malloc((size_t)asc_len);
    if (!d->asc) {
        bsc_set_error("fdk-aac: out of memory");
        free(d);
        return 0;
    }
    memcpy(d->asc, asc, (size_t)asc_len);
    d->asc_len = (size_t)asc_len;
    if (aac_dec_configure(d) != 0) {
        free(d->asc);
        free(d);
        return 0;
    }
    return (uint64_t)(uintptr_t)d;
}

void bsc_aac_dec_close(uint64_t h)
{
    BscAacDec *d = (BscAacDec *)bsc_handle_ptr(h, BSC_MAGIC_ADEC, "bsc_aac_dec_close");
    if (!d) return;
    if (d->dec) aacDecoder_Close(d->dec);
    free(d->asc);
    d->magic = 0;
    free(d);
}

void bsc_aac_dec_reset(uint64_t h)
{
    BscAacDec *d = (BscAacDec *)bsc_handle_ptr(h, BSC_MAGIC_ADEC, "bsc_aac_dec_reset");
    if (!d) return;
    if (d->dec) {
        aacDecoder_Close(d->dec);
        d->dec = NULL;
    }
    (void)aac_dec_configure(d);
}

int32_t bsc_aac_dec_frame(uint64_t h, const uint8_t *data, uint64_t len,
                          uint8_t *out_pcm_s16le, uint64_t out_cap,
                          int64_t *out_bytes, int64_t *out_sample_rate, int64_t *out_channels)
{
    BscAacDec *d = (BscAacDec *)bsc_handle_ptr(h, BSC_MAGIC_ADEC, "bsc_aac_dec_frame");
    AAC_DECODER_ERROR err;
    CStreamInfo *si;
    UINT remaining;
    size_t sent = 0;
    int tries = 0;

    if (!d) return -1;
    if (!d->dec) {
        bsc_set_error("fdk-aac decoder: not initialized/reset failed");
        return -1;
    }
    if (!data || len == 0 || len > (uint64_t)UINT_MAX) {
        bsc_set_error("fdk-aac: invalid AAC access unit");
        return -1;
    }
    if (!out_pcm_s16le || out_cap < 4) {
        bsc_set_error("fdk-aac: invalid PCM output buffer");
        return -1;
    }

    remaining = (UINT)len;
    while (remaining > 0 && tries < 8) {
        UCHAR *p[1];
        UINT sz[1];
        UINT valid = remaining;
        UINT copied;
        p[0] = (UCHAR *)(data + sent);
        sz[0] = remaining;
        err = aacDecoder_Fill(d->dec, p, sz, &valid);
        if (err != AAC_DEC_OK) {
            bsc_errf("fdk-aac: aacDecoder_Fill failed (0x%x)", (unsigned)err);
            return -1;
        }
        copied = remaining - valid;
        sent += copied;
        remaining = valid;
        if (copied == 0) break;
        tries++;
    }
    if (remaining != 0) {
        bsc_errf("fdk-aac: decoder input buffer full (%u bytes of AU remain)", (unsigned)remaining);
        return -1;
    }

    err = aacDecoder_DecodeFrame(d->dec, (INT_PCM *)out_pcm_s16le,
                                 (INT)(out_cap / sizeof(INT_PCM)), 0);
    if (err != AAC_DEC_OK) {
        bsc_errf("fdk-aac: aacDecoder_DecodeFrame failed (0x%x)", (unsigned)err);
        return -1;
    }
    si = aacDecoder_GetStreamInfo(d->dec);
    if (!si || si->frameSize <= 0 || si->numChannels <= 0 || si->sampleRate <= 0) {
        bsc_set_error("fdk-aac: invalid stream info after decode");
        return -1;
    }
    {
        size_t bytes = (size_t)si->frameSize * (size_t)si->numChannels * sizeof(INT_PCM);
        if (bytes > (size_t)out_cap) {
            bsc_errf("fdk-aac: PCM output buffer too small (need %zu, got %llu)",
                     bytes, (unsigned long long)out_cap);
            return -1;
        }
        if (out_bytes) *out_bytes = (int64_t)bytes;
        if (out_sample_rate) *out_sample_rate = (int64_t)si->sampleRate;
        if (out_channels) *out_channels = (int64_t)si->numChannels;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* AAC encoder (fdk-aac)                                              */
/* ------------------------------------------------------------------ */

typedef struct {
    uint8_t *data;
    size_t size;
} BscBytePacket;

typedef struct {
    uint32_t magic;
    HANDLE_AACENCODER enc;
    int64_t sample_rate;
    int64_t channels;
    int64_t bitrate_kbps;
    uint32_t frame_length;
    int input_channels;
    size_t frame_bytes;
    uint8_t asc[64];
    size_t asc_len;
    uint8_t *outbuf;
    size_t outcap;
    uint8_t *pending;
    size_t pending_len;
    size_t pending_cap;
    BscBytePacket *pkts;
    size_t p_head;
    size_t p_count;
    size_t p_cap;
    size_t p_bytes;
    int flushed;
} BscAacEnc;

static int aac_enc_queue_push(BscAacEnc *e, const uint8_t *data, size_t size)
{
    uint8_t *copy;
    BscBytePacket *p;
    if (size == 0) return 0;
    if (e->p_count >= BSC_AAC_MAX_QUEUE_PACKETS ||
        size > BSC_AAC_MAX_QUEUE_BYTES ||
        e->p_bytes > BSC_AAC_MAX_QUEUE_BYTES - size) {
        bsc_set_error("fdk-aac encoder: packet queue limit exceeded");
        return -1;
    }
    if (e->p_head > 0 && e->p_head + e->p_count + 1 > e->p_cap) {
        memmove(e->pkts, e->pkts + e->p_head, e->p_count * sizeof(BscBytePacket));
        e->p_head = 0;
    }
    if (e->p_head + e->p_count + 1 > e->p_cap) {
        size_t cap = e->p_cap ? e->p_cap * 2 : 16;
        BscBytePacket *np;
        while (cap < e->p_head + e->p_count + 1) cap *= 2;
        np = (BscBytePacket *)realloc(e->pkts, cap * sizeof(BscBytePacket));
        if (!np) {
            bsc_set_error("fdk-aac encoder: out of memory");
            return -1;
        }
        e->pkts = np;
        e->p_cap = cap;
    }
    copy = (uint8_t *)malloc(size);
    if (!copy) {
        bsc_set_error("fdk-aac encoder: out of memory");
        return -1;
    }
    memcpy(copy, data, size);
    p = &e->pkts[e->p_head + e->p_count];
    p->data = copy;
    p->size = size;
    e->p_count++;
    e->p_bytes += size;
    return 0;
}

static int aac_enc_encode_block(BscAacEnc *e, const uint8_t *pcm, int num_samples)
{
    AACENC_BufDesc in_desc, out_desc;
    AACENC_InArgs in_args;
    AACENC_OutArgs out_args;
    AACENC_ERROR err;
    INT in_id = IN_AUDIO_DATA;
    INT out_id = OUT_BITSTREAM_DATA;
    void *in_ptr = (void *)(uintptr_t)pcm;
    void *out_ptr = e->outbuf;
    INT in_size = num_samples * (INT)sizeof(INT_PCM);
    INT in_el_size = (INT)sizeof(INT_PCM);
    INT out_size = (INT)e->outcap;
    INT out_el_size = 1;

    memset(&in_desc, 0, sizeof(in_desc));
    memset(&out_desc, 0, sizeof(out_desc));
    memset(&in_args, 0, sizeof(in_args));
    memset(&out_args, 0, sizeof(out_args));

    in_desc.numBufs = 1;
    in_desc.bufs = &in_ptr;
    in_desc.bufferIdentifiers = &in_id;
    in_desc.bufSizes = &in_size;
    in_desc.bufElSizes = &in_el_size;
    out_desc.numBufs = 1;
    out_desc.bufs = &out_ptr;
    out_desc.bufferIdentifiers = &out_id;
    out_desc.bufSizes = &out_size;
    out_desc.bufElSizes = &out_el_size;
    in_args.numInSamples = num_samples;

    err = aacEncEncode(e->enc, &in_desc, &out_desc, &in_args, &out_args);
    if (err != AACENC_OK) {
        bsc_errf("fdk-aac: aacEncEncode failed (0x%x)", (unsigned)err);
        return -1;
    }
    if (out_args.numOutBytes < 0 || (size_t)out_args.numOutBytes > e->outcap) {
        bsc_errf("fdk-aac: invalid encoded size %d (cap %zu)",
                 (int)out_args.numOutBytes, e->outcap);
        return -1;
    }
    if (out_args.numOutBytes > 0) {
        if (aac_enc_queue_push(e, e->outbuf, (size_t)out_args.numOutBytes) != 0) {
            return -1;
        }
    }
    return 0;
}

uint64_t bsc_aac_enc_open(int64_t sample_rate, int64_t channels, int64_t bitrate_kbps)
{
    BscAacEnc *e;
    AACENC_ERROR err;
    AACENC_InfoStruct info;
    int bitrate_bps;

    if (channels < 1 || channels > 2) {
        bsc_errf("fdk-aac: unsupported channel count %lld (1..2)",
                 (long long)channels);
        return 0;
    }
    if (sample_rate < 8000 || sample_rate > 96000) {
        bsc_errf("fdk-aac: unsupported sample rate %lld (8000..96000)",
                 (long long)sample_rate);
        return 0;
    }
    if (bitrate_kbps < 0 || bitrate_kbps > 1024) {
        bsc_errf("fdk-aac: unsupported bitrate %lld kbps", (long long)bitrate_kbps);
        return 0;
    }
    if (bitrate_kbps == 0) {
        bitrate_kbps = (channels == 1) ? 64 : 128;
    }
    bitrate_bps = (int)(bitrate_kbps * 1000);

    e = (BscAacEnc *)calloc(1, sizeof(BscAacEnc));
    if (!e) {
        bsc_set_error("fdk-aac: out of memory");
        return 0;
    }
    e->magic = BSC_MAGIC_AENC;
    e->sample_rate = sample_rate;
    e->channels = channels;
    e->bitrate_kbps = bitrate_kbps;

    err = aacEncOpen(&e->enc, 0, (UINT)channels);
    if (err != AACENC_OK) {
        bsc_errf("fdk-aac: aacEncOpen failed (0x%x)", (unsigned)err);
        free(e);
        return 0;
    }
    if ((err = aacEncoder_SetParam(e->enc, AACENC_AOT, 2)) != AACENC_OK ||
        (err = aacEncoder_SetParam(e->enc, AACENC_SAMPLERATE, (UINT)sample_rate)) != AACENC_OK ||
        (err = aacEncoder_SetParam(e->enc, AACENC_CHANNELMODE,
                                   channels == 1 ? MODE_1 : MODE_2)) != AACENC_OK ||
        (err = aacEncoder_SetParam(e->enc, AACENC_BITRATE, (UINT)bitrate_bps)) != AACENC_OK ||
        (err = aacEncoder_SetParam(e->enc, AACENC_TRANSMUX, TT_MP4_RAW)) != AACENC_OK ||
        (err = aacEncoder_SetParam(e->enc, AACENC_AFTERBURNER, 1)) != AACENC_OK) {
        bsc_errf("fdk-aac: aacEncoder_SetParam failed (0x%x)", (unsigned)err);
        aacEncClose(&e->enc);
        free(e);
        return 0;
    }
    err = aacEncEncode(e->enc, NULL, NULL, NULL, NULL);
    if (err != AACENC_OK) {
        bsc_errf("fdk-aac: aacEncEncode(init) failed (0x%x)", (unsigned)err);
        aacEncClose(&e->enc);
        free(e);
        return 0;
    }
    memset(&info, 0, sizeof(info));
    err = aacEncInfo(e->enc, &info);
    if (err != AACENC_OK) {
        bsc_errf("fdk-aac: aacEncInfo failed (0x%x)", (unsigned)err);
        aacEncClose(&e->enc);
        free(e);
        return 0;
    }
    if (info.frameLength == 0 || info.inputChannels == 0 ||
        info.inputChannels > 2 || info.confSize == 0 || info.confSize > sizeof(e->asc)) {
        bsc_set_error("fdk-aac: invalid encoder info");
        aacEncClose(&e->enc);
        free(e);
        return 0;
    }
    if ((int)info.inputChannels != (int)channels) {
        bsc_errf("fdk-aac: encoder inputChannels=%u differs from requested %lld",
                 (unsigned)info.inputChannels, (long long)channels);
        aacEncClose(&e->enc);
        free(e);
        return 0;
    }
    e->frame_length = info.frameLength;
    e->input_channels = (int)info.inputChannels;
    e->frame_bytes = (size_t)info.frameLength * (size_t)info.inputChannels * sizeof(INT_PCM);
    e->asc_len = (size_t)info.confSize;
    memcpy(e->asc, info.confBuf, e->asc_len);

    e->outcap = info.maxOutBufBytes + 2048;
    if (e->outcap < 8192) e->outcap = 8192;
    e->outbuf = (uint8_t *)malloc(e->outcap);
    if (!e->outbuf) {
        bsc_set_error("fdk-aac: out of memory");
        aacEncClose(&e->enc);
        free(e);
        return 0;
    }
    return (uint64_t)(uintptr_t)e;
}

void bsc_aac_enc_close(uint64_t h)
{
    BscAacEnc *e = (BscAacEnc *)bsc_handle_ptr(h, BSC_MAGIC_AENC, "bsc_aac_enc_close");
    if (!e) return;
    if (e->enc) aacEncClose(&e->enc);
    while (e->p_count > 0) {
        free(e->pkts[e->p_head].data);
        e->p_head++;
        e->p_count--;
    }
    free(e->pkts);
    free(e->pending);
    free(e->outbuf);
    e->magic = 0;
    free(e);
}

uint64_t bsc_aac_enc_asc_size(uint64_t h)
{
    BscAacEnc *e = (BscAacEnc *)bsc_handle_ptr(h, BSC_MAGIC_AENC, "bsc_aac_enc_asc_size");
    if (!e) return 0;
    return (uint64_t)e->asc_len;
}

int32_t bsc_aac_enc_copy_asc(uint64_t h, uint8_t *out, uint64_t cap)
{
    BscAacEnc *e = (BscAacEnc *)bsc_handle_ptr(h, BSC_MAGIC_AENC, "bsc_aac_enc_copy_asc");
    if (!e) return -1;
    if (e->asc_len == 0) return 0;
    if (!out || cap < (uint64_t)e->asc_len) {
        bsc_errf("bsc_aac_enc_copy_asc: buffer too small (need %zu, got %llu)",
                 e->asc_len, (unsigned long long)cap);
        return -1;
    }
    memcpy(out, e->asc, e->asc_len);
    return (int32_t)e->asc_len;
}

int32_t bsc_aac_enc_push(uint64_t h, const uint8_t *pcm_s16le, uint64_t len)
{
    BscAacEnc *e = (BscAacEnc *)bsc_handle_ptr(h, BSC_MAGIC_AENC, "bsc_aac_enc_push");
    if (!e) return -1;
    if (e->flushed) {
        bsc_set_error("bsc_aac_enc_push: encoder already flushed");
        return -1;
    }
    if (len == 0) return 0;
    if (!pcm_s16le) {
        bsc_set_error("bsc_aac_enc_push: null PCM buffer");
        return -1;
    }
    if (len > (uint64_t)SIZE_MAX || e->pending_len > SIZE_MAX - (size_t)len) {
        bsc_set_error("bsc_aac_enc_push: input too large");
        return -1;
    }
    if (e->pending_len + (size_t)len > e->pending_cap) {
        size_t cap = e->pending_cap ? e->pending_cap : e->frame_bytes * 2;
        uint8_t *np;
        if (cap < e->frame_bytes * 2) cap = e->frame_bytes * 2;
        while (cap < e->pending_len + (size_t)len) {
            if (cap > SIZE_MAX / 2) { cap = e->pending_len + (size_t)len; break; }
            cap *= 2;
        }
        np = (uint8_t *)realloc(e->pending, cap);
        if (!np) {
            bsc_set_error("fdk-aac encoder: out of memory");
            return -1;
        }
        e->pending = np;
        e->pending_cap = cap;
    }
    memcpy(e->pending + e->pending_len, pcm_s16le, (size_t)len);
    e->pending_len += (size_t)len;

    while (e->pending_len >= e->frame_bytes) {
        int samples = (int)(e->frame_bytes / sizeof(INT_PCM));
        if (aac_enc_encode_block(e, e->pending, samples) != 0) return -1;
        if (e->pending_len > e->frame_bytes) {
            memmove(e->pending, e->pending + e->frame_bytes,
                    e->pending_len - e->frame_bytes);
        }
        e->pending_len -= e->frame_bytes;
    }
    return 0;
}

int32_t bsc_aac_enc_flush(uint64_t h)
{
    BscAacEnc *e = (BscAacEnc *)bsc_handle_ptr(h, BSC_MAGIC_AENC, "bsc_aac_enc_flush");
    int guard = 0;
    if (!e) return -1;
    if (e->flushed) return 0;

    if (e->pending_len > 0) {
        size_t group_bytes = (size_t)e->input_channels * sizeof(INT_PCM);
        size_t rem = e->pending_len % group_bytes;
        if (rem != 0) {
            size_t pad = group_bytes - rem;
            uint8_t *np;
            if (e->pending_len + pad > e->pending_cap) {
                np = (uint8_t *)realloc(e->pending, e->pending_len + pad);
                if (!np) {
                    bsc_set_error("fdk-aac encoder: out of memory");
                    return -1;
                }
                e->pending = np;
                e->pending_cap = e->pending_len + pad;
            }
            memset(e->pending + e->pending_len, 0, pad);
            e->pending_len += pad;
        }
        {
            int samples = (int)(e->pending_len / sizeof(INT_PCM));
            if (aac_enc_encode_block(e, e->pending, samples) != 0) return -1;
        }
        e->pending_len = 0;
    }

    for (;;) {
        AACENC_BufDesc out_desc;
        AACENC_InArgs in_args;
        AACENC_OutArgs out_args;
        AACENC_ERROR err;
        INT out_id = OUT_BITSTREAM_DATA;
        void *out_ptr = e->outbuf;
        INT out_size = (INT)e->outcap;
        INT out_el_size = 1;

        memset(&out_desc, 0, sizeof(out_desc));
        memset(&in_args, 0, sizeof(in_args));
        memset(&out_args, 0, sizeof(out_args));
        out_desc.numBufs = 1;
        out_desc.bufs = &out_ptr;
        out_desc.bufferIdentifiers = &out_id;
        out_desc.bufSizes = &out_size;
        out_desc.bufElSizes = &out_el_size;
        in_args.numInSamples = -1;

        err = aacEncEncode(e->enc, NULL, &out_desc, &in_args, &out_args);
        if (out_args.numOutBytes < 0 || (size_t)out_args.numOutBytes > e->outcap) {
            bsc_errf("fdk-aac: invalid flush packet size %d", (int)out_args.numOutBytes);
            return -1;
        }
        if (out_args.numOutBytes > 0) {
            if (aac_enc_queue_push(e, e->outbuf, (size_t)out_args.numOutBytes) != 0) {
                return -1;
            }
        }
        if (err == AACENC_ENCODE_EOF) break;
        if (err != AACENC_OK) {
            bsc_errf("fdk-aac: flush aacEncEncode failed (0x%x)", (unsigned)err);
            return -1;
        }
        if (out_args.numOutBytes == 0) break;
        if (++guard > 64) break;
    }
    e->flushed = 1;
    return 0;
}

uint64_t bsc_aac_enc_packet_count(uint64_t h)
{
    BscAacEnc *e = (BscAacEnc *)bsc_handle_ptr(h, BSC_MAGIC_AENC, "bsc_aac_enc_packet_count");
    if (!e) return 0;
    return (uint64_t)e->p_count;
}

int32_t bsc_aac_enc_peek_packet(uint64_t h, int64_t *out_size)
{
    BscAacEnc *e = (BscAacEnc *)bsc_handle_ptr(h, BSC_MAGIC_AENC, "bsc_aac_enc_peek_packet");
    if (!e) return 0;
    if (e->p_count == 0) return 0;
    if (out_size) *out_size = (int64_t)e->pkts[e->p_head].size;
    return 1;
}

int32_t bsc_aac_enc_take_packet(uint64_t h, uint8_t *out, uint64_t cap)
{
    BscAacEnc *e = (BscAacEnc *)bsc_handle_ptr(h, BSC_MAGIC_AENC, "bsc_aac_enc_take_packet");
    BscBytePacket *p;
    if (!e) return -1;
    if (e->p_count == 0) {
        bsc_set_error("bsc_aac_enc_take_packet: queue empty");
        return -1;
    }
    p = &e->pkts[e->p_head];
    if (p->size > (size_t)INT32_MAX) {
        bsc_set_error("bsc_aac_enc_take_packet: packet too large");
        return -1;
    }
    if (!out || cap < (uint64_t)p->size) {
        bsc_errf("bsc_aac_enc_take_packet: buffer too small (need %zu, got %llu)",
                 p->size, (unsigned long long)cap);
        return -1;
    }
    memcpy(out, p->data, p->size);
    {
        int32_t n = (int32_t)p->size;
        e->p_bytes -= p->size;
        free(p->data);
        p->data = NULL;
        e->p_head++;
        e->p_count--;
        if (e->p_count == 0) e->p_head = 0;
        return n;
    }
}
