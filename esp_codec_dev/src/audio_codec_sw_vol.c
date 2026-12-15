/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"

#include "audio_codec_sw_vol.h"

static const char *TAG = "SW_VOL";

#define GAIN_0DB_SHIFT    (15)
#define RAMP_FRAC_BITS    (16)
#define SW_VOL_MIN_DB     (-96.0f)
#define SW_VOL_MAX_DB     (48.0f)
#define SW_VOL_24BIT_MAX  (0x7FFFFF)
#define SW_VOL_24BIT_MIN  (-0x800000)

typedef struct {
    audio_codec_vol_if_t         base;
    esp_codec_dev_sample_info_t  fs;
    int32_t                      gain;
    bool                         is_open;
    int32_t                      cur;
    int64_t                      cur_fp;
    int64_t                      target_fp;
    int64_t                      step_fp;
    int                          active_ch;
    int                          block_size;
    int                          duration;
} audio_vol_t;

static inline int32_t _read_sample(const uint8_t *ptr, int bits)
{
    if (bits == 8) {
        return (int32_t)((int8_t)ptr[0]);
    }
    if (bits == 16) {
        int16_t v;
        memcpy(&v, ptr, sizeof(v));
        return (int32_t)v;
    }
    if (bits == 24) {
        int32_t v = (int32_t)(ptr[0] | ((uint32_t)ptr[1] << 8) | ((uint32_t)ptr[2] << 16));
        if (v & 0x800000) {
            v |= (int32_t)0xFF000000U;
        }
        return v;
    }
    int32_t v;
    memcpy(&v, ptr, sizeof(v));
    return v;
}

static inline void _write_sample(uint8_t *ptr, int bits, int64_t val)
{
    if (bits == 8) {
        if (val > INT8_MAX) {
            val = INT8_MAX;
        } else if (val < INT8_MIN) {
            val = INT8_MIN;
        }
        ptr[0] = (uint8_t)((int8_t)val);
        return;
    }
    if (bits == 16) {
        if (val > INT16_MAX) {
            val = INT16_MAX;
        } else if (val < INT16_MIN) {
            val = INT16_MIN;
        }
        int16_t v = (int16_t)val;
        memcpy(ptr, &v, sizeof(v));
        return;
    }
    if (bits == 24) {
        if (val > SW_VOL_24BIT_MAX) {
            val = SW_VOL_24BIT_MAX;
        } else if (val < SW_VOL_24BIT_MIN) {
            val = SW_VOL_24BIT_MIN;
        }
        ptr[0] = (uint8_t)(val & 0xFF);
        ptr[1] = (uint8_t)((val >> 8) & 0xFF);
        ptr[2] = (uint8_t)((val >> 16) & 0xFF);
        return;
    }
    if (val > INT32_MAX) {
        val = INT32_MAX;
    } else if (val < INT32_MIN) {
        val = INT32_MIN;
    }
    int32_t v = (int32_t)val;
    memcpy(ptr, &v, sizeof(v));
}

static inline void _scale_samples(const uint8_t *in, uint8_t *out, int count, int bits,
                                  int bytes_per_sample, int32_t gain)
{
    for (int i = 0; i < count; i++) {
        int32_t s = _read_sample(in, bits);
        int64_t scaled = ((int64_t)s * gain) >> GAIN_0DB_SHIFT;
        _write_sample(out, bits, scaled);
        in += bytes_per_sample;
        out += bytes_per_sample;
    }
}

static int _sw_vol_close(const audio_codec_vol_if_t *h)
{
    audio_vol_t *vol = (audio_vol_t *)h;
    if (vol == NULL) {
        ESP_LOGE(TAG, "Close failed: handle is NULL");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    vol->is_open = false;
    return ESP_CODEC_DEV_OK;
}

static int _sw_vol_open(const audio_codec_vol_if_t *h, esp_codec_dev_sample_info_t *fs, int duration)
{
    audio_vol_t *vol = (audio_vol_t *)h;
    if (vol == NULL || fs == NULL || fs->channel == 0 || fs->sample_rate == 0 || duration < 0) {
        ESP_LOGE(TAG, "Open failed: invalid handle, sample info, or duration");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (!(fs->bits_per_sample == 8 || fs->bits_per_sample == 16 ||
          fs->bits_per_sample == 24 || fs->bits_per_sample == 32)) {
        ESP_LOGE(TAG, "Open failed: unsupported bits per sample %d", fs->bits_per_sample);
        return ESP_CODEC_DEV_NOT_SUPPORT;
    }
    int active_ch = fs->channel_mask ? __builtin_popcount((unsigned int)fs->channel_mask) : (int)fs->channel;
    if (active_ch <= 0 || active_ch > (int)fs->channel) {
        ESP_LOGE(TAG, "Open failed: invalid channel_mask 0x%x for %u channels",
                 (unsigned int)fs->channel_mask, (unsigned int)fs->channel);
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    vol->fs = *fs;
    vol->active_ch = active_ch;
    vol->block_size = (vol->fs.bits_per_sample * active_ch) >> 3;
    vol->duration = duration;
    int32_t gain = __atomic_load_n(&vol->gain, __ATOMIC_ACQUIRE);
    vol->cur = gain;
    vol->cur_fp = (int64_t)gain << RAMP_FRAC_BITS;
    vol->target_fp = vol->cur_fp;
    vol->step_fp = 0;
    vol->is_open = true;
    return ESP_CODEC_DEV_OK;
}

static int _sw_vol_process(const audio_codec_vol_if_t *h, uint8_t *in, int len,
                           uint8_t *out, int out_len)
{
    audio_vol_t *vol = (audio_vol_t *)h;
    if (vol == NULL || in == NULL || out == NULL || len < 0 || out_len < len) {
        ESP_LOGE(TAG, "Process failed: invalid argument");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (vol->is_open == false) {
        ESP_LOGE(TAG, "Process failed: software volume is not open");
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    if (len == 0) {
        return ESP_CODEC_DEV_OK;
    }
    int bits = vol->fs.bits_per_sample;
    int bytes_per_sample = bits >> 3;
    int total_samples = len / bytes_per_sample;
    if (total_samples == 0) {
        return ESP_CODEC_DEV_OK;
    }
    int ch = vol->active_ch;
    int frames = total_samples / ch;
    int rem_samples = total_samples % ch;
    int frame_bytes = ch * bytes_per_sample;

    int32_t target_gain = __atomic_load_n(&vol->gain, __ATOMIC_ACQUIRE);
    int64_t new_target_fp = (int64_t)target_gain << RAMP_FRAC_BITS;
    if (new_target_fp != vol->target_fp) {
        vol->target_fp = new_target_fp;
        int64_t diff_fp = vol->target_fp - vol->cur_fp;
        int64_t total_frames = ((int64_t)vol->duration * (int64_t)vol->fs.sample_rate) / 1000;
        if (diff_fp == 0 || total_frames <= 0) {
            vol->step_fp = 0;
            vol->cur_fp = vol->target_fp;
            vol->cur = target_gain;
        } else if (diff_fp > 0) {
            vol->step_fp = (diff_fp + total_frames - 1) / total_frames;
        } else {
            vol->step_fp = -((-diff_fp + total_frames - 1) / total_frames);
        }
    }

    if (vol->step_fp == 0 && vol->cur == target_gain) {
        if (target_gain == 0) {
            memset(out, 0, (size_t)total_samples * (size_t)bytes_per_sample);
            return ESP_CODEC_DEV_OK;
        }
        _scale_samples(in, out, total_samples, bits, bytes_per_sample, vol->cur);
        return ESP_CODEC_DEV_OK;
    }

    const uint8_t *src = in;
    uint8_t *dst = out;
    for (int i = 0; i < frames; i++) {
        _scale_samples(src, dst, ch, bits, bytes_per_sample, vol->cur);
        src += frame_bytes;
        dst += frame_bytes;
        if (vol->step_fp != 0) {
            vol->cur_fp += vol->step_fp;
            if ((vol->step_fp > 0 && vol->cur_fp >= vol->target_fp) ||
                (vol->step_fp < 0 && vol->cur_fp <= vol->target_fp)) {
                vol->cur_fp = vol->target_fp;
                vol->step_fp = 0;
            }
            vol->cur = (int32_t)(vol->cur_fp >> RAMP_FRAC_BITS);
        }
    }
    if (rem_samples > 0) {
        _scale_samples(src, dst, rem_samples, bits, bytes_per_sample, vol->cur);
    }
    return ESP_CODEC_DEV_OK;
}

static int _sw_vol_set(const audio_codec_vol_if_t *h, float db_value)
{
    audio_vol_t *vol = (audio_vol_t *)h;
    if (vol == NULL) {
        ESP_LOGE(TAG, "Set volume failed: handle is NULL");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    int32_t gain;
    if (db_value <= SW_VOL_MIN_DB) {
        gain = 0;
    } else {
        float clamped_db = db_value > SW_VOL_MAX_DB ? SW_VOL_MAX_DB : db_value;
        gain = (int32_t)(exp((double)clamped_db / 20.0 * log(10.0)) * (1 << GAIN_0DB_SHIFT));
    }
    __atomic_store_n(&vol->gain, gain, __ATOMIC_RELEASE);
    return ESP_CODEC_DEV_OK;
}

const audio_codec_vol_if_t *audio_codec_new_sw_vol(void)
{
    audio_vol_t *vol = calloc(1, sizeof(audio_vol_t));
    if (vol == NULL) {
        ESP_LOGE(TAG, "No memory for software volume");
        return NULL;
    }
    vol->base.open = _sw_vol_open;
    vol->base.set_vol = _sw_vol_set;
    vol->base.process = _sw_vol_process;
    vol->base.close = _sw_vol_close;
    vol->cur = 0;
    vol->gain = 0;
    return &vol->base;
}
