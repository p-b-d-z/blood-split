#ifndef BSC_CODEC_SHIM_H
#define BSC_CODEC_SHIM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Codec identifiers used by bsc_dec_open / bsc_enc_open. */
#define BSC_CODEC_H264 1
#define BSC_CODEC_H265 2

/* Last error message. Never returns NULL. */
const char *bsc_last_error(void);
void bsc_set_error(const char *msg);

/* ---------------- Video decoders (OpenH264 / libde265) ---------------- */
uint64_t bsc_dec_open(int32_t codec);
void bsc_dec_close(uint64_t h);
int32_t bsc_dec_push(uint64_t h, const uint8_t *data, uint64_t len, int64_t pts_us);
int32_t bsc_dec_flush(uint64_t h);
int32_t bsc_dec_peek(uint64_t h, int64_t *out_w, int64_t *out_h, int64_t *out_pts_us);
int32_t bsc_dec_take(uint64_t h, uint8_t *out_rgba, uint64_t cap);
void bsc_dec_reset(uint64_t h);
void bsc_dec_set_target(uint64_t h, int64_t target_pts_us);
void bsc_dec_clear_target(uint64_t h);
void bsc_dec_set_scale(uint64_t h, int32_t out_w, int32_t out_h);
int32_t bsc_dec_target_dropped_after(uint64_t h);

/* ---------------- Video encoders (x264 / x265) ---------------- */
uint64_t bsc_enc_open(int32_t codec, int64_t width, int64_t height,
                      int64_t fps_num, int64_t fps_den, int64_t bitrate_kbps);
void bsc_enc_close(uint64_t h);
int32_t bsc_enc_push(uint64_t h, const uint8_t *rgba, uint64_t len, int64_t pts_us);
int32_t bsc_enc_flush(uint64_t h);
uint64_t bsc_enc_params_size(uint64_t h);
int32_t bsc_enc_copy_params(uint64_t h, uint8_t *out, uint64_t cap);
uint64_t bsc_enc_packet_count(uint64_t h);
int32_t bsc_enc_peek_packet(uint64_t h, int64_t *out_pts_us, int32_t *out_key, int64_t *out_size);
int32_t bsc_enc_take_packet(uint64_t h, uint8_t *out, uint64_t cap);

/* ---------------- AAC decoder (fdk-aac) ---------------- */
uint64_t bsc_aac_dec_open(const uint8_t *asc, uint64_t asc_len);
void bsc_aac_dec_close(uint64_t h);
int32_t bsc_aac_dec_frame(uint64_t h, const uint8_t *data, uint64_t len,
                          uint8_t *out_pcm_s16le, uint64_t out_cap,
                          int64_t *out_bytes, int64_t *out_sample_rate, int64_t *out_channels);
void bsc_aac_dec_reset(uint64_t h);

/* ---------------- AAC encoder (fdk-aac) ---------------- */
uint64_t bsc_aac_enc_open(int64_t sample_rate, int64_t channels, int64_t bitrate_kbps);
void bsc_aac_enc_close(uint64_t h);
uint64_t bsc_aac_enc_asc_size(uint64_t h);
int32_t bsc_aac_enc_copy_asc(uint64_t h, uint8_t *out, uint64_t cap);
int32_t bsc_aac_enc_push(uint64_t h, const uint8_t *pcm_s16le, uint64_t len);
int32_t bsc_aac_enc_flush(uint64_t h);
uint64_t bsc_aac_enc_packet_count(uint64_t h);
int32_t bsc_aac_enc_peek_packet(uint64_t h, int64_t *out_size);
int32_t bsc_aac_enc_take_packet(uint64_t h, uint8_t *out, uint64_t cap);

#ifdef __cplusplus
}
#endif

#endif /* BSC_CODEC_SHIM_H */
