/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "unity.h"

#include "audio_codec_data_if.h"
#include "esp_codec_dev.h"
#include "my_codec.h"

#define SW_VOL_TEST_GAIN_SHIFT       (15)
#define SW_VOL_TEST_RAMP_MS          (50)
#define SW_VOL_TEST_48K_RAMP_FRAMES  (48000 * SW_VOL_TEST_RAMP_MS / 1000)
#define SW_VOL_TEST_16K_RAMP_FRAMES  (16000 * SW_VOL_TEST_RAMP_MS / 1000)
#define SW_VOL_TEST_CHUNK_FRAMES     (128)

/**
 * @brief  Mock output data interface that captures written PCM samples
 */
typedef struct {
    audio_codec_data_if_t        base;           /*!< Base data interface */
    esp_codec_dev_sample_info_t  fmt;            /*!< Last configured stream format */
    int16_t                     *capture;        /*!< Capture buffer for written PCM data */
    int                          cap_samples;    /*!< Capacity of capture buffer in int16 samples */
    int                          cap_bytes;      /*!< Capacity of capture buffer in bytes */
    int                          written;        /*!< Number of int16 samples captured so far */
    int                          written_bytes;  /*!< Number of bytes captured so far */
    bool                         is_open;        /*!< True while data interface is open */
} sw_vol_capture_data_t;

static int _cap_data_open(const audio_codec_data_if_t *h, void *data_cfg, int cfg_size)
{
    (void)data_cfg;
    (void)cfg_size;
    sw_vol_capture_data_t *d = (sw_vol_capture_data_t *)h;
    d->is_open = true;
    return ESP_CODEC_DEV_OK;
}

static bool _cap_data_is_open(const audio_codec_data_if_t *h)
{
    sw_vol_capture_data_t *d = (sw_vol_capture_data_t *)h;
    return d->is_open;
}

static int _cap_data_set_fmt(const audio_codec_data_if_t *h, esp_codec_dev_type_t dev_caps,
                             esp_codec_dev_sample_info_t *fs)
{
    (void)dev_caps;
    sw_vol_capture_data_t *d = (sw_vol_capture_data_t *)h;
    d->fmt = *fs;
    return ESP_CODEC_DEV_OK;
}

static int _cap_data_write(const audio_codec_data_if_t *h, uint8_t *data, int size)
{
    sw_vol_capture_data_t *d = (sw_vol_capture_data_t *)h;
    int room = d->cap_bytes - d->written_bytes;
    int to_copy = size < room ? size : room;
    if (to_copy > 0) {
        memcpy((uint8_t *)d->capture + d->written_bytes, data, (size_t)to_copy);
        d->written_bytes += to_copy;
        d->written = d->written_bytes / (int)sizeof(int16_t);
    }
    return ESP_CODEC_DEV_OK;
}

static void _cap_data_reset(sw_vol_capture_data_t *d)
{
    d->written = 0;
    d->written_bytes = 0;
}

static int _cap_data_close(const audio_codec_data_if_t *h)
{
    sw_vol_capture_data_t *d = (sw_vol_capture_data_t *)h;
    d->is_open = false;
    return ESP_CODEC_DEV_OK;
}

static sw_vol_capture_data_t *_cap_data_new(int max_samples)
{
    sw_vol_capture_data_t *d = (sw_vol_capture_data_t *)calloc(1, sizeof(sw_vol_capture_data_t));
    TEST_ASSERT_NOT_NULL(d);
    d->capture = (int16_t *)calloc((size_t)max_samples, sizeof(int16_t));
    TEST_ASSERT_NOT_NULL(d->capture);
    d->cap_samples = max_samples;
    d->cap_bytes = max_samples * (int)sizeof(int16_t);
    d->base.open = _cap_data_open;
    d->base.is_open = _cap_data_is_open;
    d->base.set_fmt = _cap_data_set_fmt;
    d->base.write = _cap_data_write;
    d->base.close = _cap_data_close;
    d->base.open(&d->base, NULL, 0);
    return d;
}

static void _cap_data_delete(sw_vol_capture_data_t *d)
{
    if (d == NULL) {
        return;
    }
    free(d->capture);
    audio_codec_delete_data_if(&d->base);
}

static int16_t _expected_sample_for_vol(int vol, int16_t in_sample)
{
    if (vol <= 0) {
        return 0;
    }
    float db = (vol >= 100) ? 0.0f : (-50.0f + (float)vol * 0.5f);
    int32_t gain = (int32_t)(exp((double)db / 20.0 * log(10.0)) * (1 << SW_VOL_TEST_GAIN_SHIFT));
    return (int16_t)(((int32_t)in_sample * gain) >> SW_VOL_TEST_GAIN_SHIFT);
}

static void _write_constant_frames(esp_codec_dev_handle_t dev, int channels, int frames, int16_t sample_val)
{
    int16_t chunk[SW_VOL_TEST_CHUNK_FRAMES * 2];
    int remaining = frames;
    while (remaining > 0) {
        int n = remaining < SW_VOL_TEST_CHUNK_FRAMES ? remaining : SW_VOL_TEST_CHUNK_FRAMES;
        for (int i = 0; i < n * channels; i++) {
            chunk[i] = sample_val;
        }
        int ret = esp_codec_dev_write(dev, chunk, n * channels * (int)sizeof(int16_t));
        TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, ret);
        remaining -= n;
    }
}

static void test_sw_vol_low_volume_ramps_after_open(void)
{
    const int frames = SW_VOL_TEST_48K_RAMP_FRAMES + 100;
    const int channels = 2;
    sw_vol_capture_data_t *cap = _cap_data_new(frames * channels);

    esp_codec_dev_cfg_t cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = NULL,
        .data_if = &cap->base,
    };
    esp_codec_dev_handle_t dev = esp_codec_dev_new(&cfg);
    TEST_ASSERT_NOT_NULL(dev);

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .sample_rate = 48000,
        .channel = channels,
    };
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_open(dev, &fs));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_set_out_vol(dev, 30));

    _write_constant_frames(dev, channels, frames, INT16_MAX);
    TEST_ASSERT_EQUAL_INT(frames * channels, cap->written);

    int16_t target = _expected_sample_for_vol(30, INT16_MAX);
    TEST_ASSERT_GREATER_THAN_INT16(0, target);

    for (int f = 0; f < frames; f++) {
        int16_t left = cap->capture[f * channels];
        int16_t right = cap->capture[f * channels + 1];
        TEST_ASSERT_EQUAL_INT16(left, right);
        if (f > 0) {
            TEST_ASSERT_GREATER_OR_EQUAL_INT16(cap->capture[(f - 1) * channels], left);
        }
    }

    int16_t mid = cap->capture[(SW_VOL_TEST_48K_RAMP_FRAMES / 2) * channels];
    TEST_ASSERT_GREATER_THAN_INT16(0, mid);
    TEST_ASSERT_LESS_THAN_INT16(target, mid);

    for (int f = SW_VOL_TEST_48K_RAMP_FRAMES; f < frames; f++) {
        TEST_ASSERT_EQUAL_INT16(target, cap->capture[f * channels]);
    }

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_close(dev));
    esp_codec_dev_delete(dev);
    _cap_data_delete(cap);
}

static void test_sw_vol_adjacent_step_ramps_both_directions(void)
{
    const int frames = SW_VOL_TEST_48K_RAMP_FRAMES + 100;
    sw_vol_capture_data_t *cap = _cap_data_new(frames);

    esp_codec_dev_cfg_t cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = NULL,
        .data_if = &cap->base,
    };
    esp_codec_dev_handle_t dev = esp_codec_dev_new(&cfg);
    TEST_ASSERT_NOT_NULL(dev);

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .sample_rate = 48000,
        .channel = 1,
    };
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_open(dev, &fs));

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_set_out_vol(dev, 100));
    _write_constant_frames(dev, 1, frames, INT16_MAX);
    int16_t target_100 = _expected_sample_for_vol(100, INT16_MAX);
    TEST_ASSERT_EQUAL_INT16(target_100, cap->capture[frames - 1]);

    _cap_data_reset(cap);
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_set_out_vol(dev, 99));
    _write_constant_frames(dev, 1, frames, INT16_MAX);
    int16_t target_99 = _expected_sample_for_vol(99, INT16_MAX);
    TEST_ASSERT_LESS_THAN_INT16(target_100, target_99);

    for (int f = 1; f < frames; f++) {
        TEST_ASSERT_LESS_OR_EQUAL_INT16(cap->capture[f - 1], cap->capture[f]);
    }
    TEST_ASSERT_EQUAL_INT16(target_99, cap->capture[SW_VOL_TEST_48K_RAMP_FRAMES]);
    TEST_ASSERT_EQUAL_INT16(target_99, cap->capture[frames - 1]);

    _cap_data_reset(cap);
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_set_out_vol(dev, 100));
    _write_constant_frames(dev, 1, frames, INT16_MAX);
    for (int f = 1; f < frames; f++) {
        TEST_ASSERT_GREATER_OR_EQUAL_INT16(cap->capture[f - 1], cap->capture[f]);
    }
    TEST_ASSERT_EQUAL_INT16(target_100, cap->capture[SW_VOL_TEST_48K_RAMP_FRAMES]);
    TEST_ASSERT_EQUAL_INT16(target_100, cap->capture[frames - 1]);

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_close(dev));
    esp_codec_dev_delete(dev);
    _cap_data_delete(cap);
}

static void test_sw_vol_low_volume_soft_mute_and_unmute(void)
{
    const int frames = SW_VOL_TEST_48K_RAMP_FRAMES + 100;
    sw_vol_capture_data_t *cap = _cap_data_new(frames);

    esp_codec_dev_cfg_t cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = NULL,
        .data_if = &cap->base,
    };
    esp_codec_dev_handle_t dev = esp_codec_dev_new(&cfg);
    TEST_ASSERT_NOT_NULL(dev);

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .sample_rate = 48000,
        .channel = 1,
    };
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_open(dev, &fs));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_set_out_vol(dev, 30));
    _write_constant_frames(dev, 1, frames, INT16_MAX);
    int16_t target = _expected_sample_for_vol(30, INT16_MAX);
    TEST_ASSERT_EQUAL_INT16(target, cap->capture[frames - 1]);

    _cap_data_reset(cap);
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_set_out_mute(dev, true));
    _write_constant_frames(dev, 1, frames, INT16_MAX);
    for (int f = 1; f < frames; f++) {
        TEST_ASSERT_LESS_OR_EQUAL_INT16(cap->capture[f - 1], cap->capture[f]);
    }
    for (int f = SW_VOL_TEST_48K_RAMP_FRAMES; f < frames; f++) {
        TEST_ASSERT_EQUAL_INT16(0, cap->capture[f]);
    }

    _cap_data_reset(cap);
    _write_constant_frames(dev, 1, 64, INT16_MAX);
    for (int f = 0; f < 64; f++) {
        TEST_ASSERT_EQUAL_INT16(0, cap->capture[f]);
    }

    _cap_data_reset(cap);
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_set_out_mute(dev, false));
    _write_constant_frames(dev, 1, frames, INT16_MAX);
    TEST_ASSERT_EQUAL_INT16(target, cap->capture[SW_VOL_TEST_48K_RAMP_FRAMES]);
    TEST_ASSERT_EQUAL_INT16(target, cap->capture[frames - 1]);

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_close(dev));
    esp_codec_dev_delete(dev);
    _cap_data_delete(cap);
}

static void test_sw_vol_16k_min_level_and_mid_ramp_retarget(void)
{
    const int frames = SW_VOL_TEST_16K_RAMP_FRAMES + 100;
    sw_vol_capture_data_t *cap = _cap_data_new(frames);

    esp_codec_dev_cfg_t cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = NULL,
        .data_if = &cap->base,
    };
    esp_codec_dev_handle_t dev = esp_codec_dev_new(&cfg);
    TEST_ASSERT_NOT_NULL(dev);

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .sample_rate = 16000,
        .channel = 1,
    };
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_open(dev, &fs));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_set_out_vol(dev, 1));

    _write_constant_frames(dev, 1, frames, INT16_MIN);
    int16_t target_1 = _expected_sample_for_vol(1, INT16_MIN);
    TEST_ASSERT_LESS_THAN_INT16(0, target_1);
    for (int f = 1; f < frames; f++) {
        TEST_ASSERT_LESS_OR_EQUAL_INT16(cap->capture[f - 1], cap->capture[f]);
    }
    TEST_ASSERT_EQUAL_INT16(target_1, cap->capture[SW_VOL_TEST_16K_RAMP_FRAMES]);

    /* Mid-ramp retargeting: start ramping to 30, switch to 80 partway through */
    _cap_data_reset(cap);
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_set_out_vol(dev, 30));
    _write_constant_frames(dev, 1, SW_VOL_TEST_16K_RAMP_FRAMES / 4, INT16_MAX);
    int16_t partial = cap->capture[cap->written - 1];
    TEST_ASSERT_GREATER_THAN_INT16(0, partial);
    TEST_ASSERT_LESS_THAN_INT16(_expected_sample_for_vol(30, INT16_MAX), partial);

    _cap_data_reset(cap);
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_set_out_vol(dev, 80));
    _write_constant_frames(dev, 1, frames, INT16_MAX);
    int16_t target_80 = _expected_sample_for_vol(80, INT16_MAX);
    for (int f = 1; f < frames; f++) {
        TEST_ASSERT_GREATER_OR_EQUAL_INT16(cap->capture[f - 1], cap->capture[f]);
    }
    TEST_ASSERT_EQUAL_INT16(target_80, cap->capture[SW_VOL_TEST_16K_RAMP_FRAMES]);

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_OK, esp_codec_dev_close(dev));
    esp_codec_dev_delete(dev);
    _cap_data_delete(cap);
}

TEST_CASE("sw_vol - low volume after open ramps to target within 50 ms", "[mock][api][vol]")
{
    test_sw_vol_low_volume_ramps_after_open();
}

TEST_CASE("sw_vol - adjacent 100 to 99 to 100 step ramps smoothly at 48 kHz", "[mock][api][vol]")
{
    test_sw_vol_adjacent_step_ramps_both_directions();
}

TEST_CASE("sw_vol - low volume soft mute ramps to silence and unmute restores", "[mock][api][vol]")
{
    test_sw_vol_low_volume_soft_mute_and_unmute();
}

TEST_CASE("sw_vol - 16 kHz min level and mid-ramp retarget converge", "[mock][api][vol]")
{
    test_sw_vol_16k_min_level_and_mid_ramp_retarget();
}

static void test_sw_vol_32bit_and_24bit_scale_and_mute(void)
{
    const int frames = SW_VOL_TEST_48K_RAMP_FRAMES + 64;
    sw_vol_capture_data_t *cap = _cap_data_new(frames * 2);

    esp_codec_dev_cfg_t cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = NULL,
        .data_if = &cap->base,
    };
    esp_codec_dev_handle_t dev = esp_codec_dev_new(&cfg);
    TEST_ASSERT_NOT_NULL(dev);

    esp_codec_dev_sample_info_t fs32 = {
        .bits_per_sample = 32,
        .sample_rate = 48000,
        .channel = 1,
    };
    TEST_ESP_OK(esp_codec_dev_open(dev, &fs32));
    TEST_ESP_OK(esp_codec_dev_set_out_vol(dev, 0));
    int32_t *cap32 = (int32_t *)cap->capture;
    for (int i = 0; i < 16; i++) {
        int32_t sample = 0x10000000;
        TEST_ESP_OK(esp_codec_dev_write(dev, &sample, sizeof(sample)));
    }
    for (int i = 0; i < 16; i++) {
        TEST_ASSERT_EQUAL_INT32(0, cap32[i]);
    }

    _cap_data_reset(cap);
    TEST_ESP_OK(esp_codec_dev_set_out_vol(dev, 100));
    for (int i = 0; i < frames; i++) {
        int32_t sample = 0x10000000;
        TEST_ESP_OK(esp_codec_dev_write(dev, &sample, sizeof(sample)));
    }
    TEST_ASSERT_EQUAL_INT32(0x10000000, cap32[frames - 1]);
    TEST_ESP_OK(esp_codec_dev_close(dev));

    esp_codec_dev_sample_info_t fs24 = {
        .bits_per_sample = 24,
        .sample_rate = 48000,
        .channel = 1,
    };
    TEST_ESP_OK(esp_codec_dev_set_out_vol(dev, 0));
    TEST_ESP_OK(esp_codec_dev_open(dev, &fs24));
    uint8_t sample24[3] = {0x11, 0x22, 0x40};
    uint8_t *cap8 = (uint8_t *)cap->capture;
    memset(cap8, 0xA5, 6);
    _cap_data_reset(cap);
    TEST_ESP_OK(esp_codec_dev_write(dev, sample24, sizeof(sample24)));
    TEST_ASSERT_EQUAL_INT(3, cap->written_bytes);
    TEST_ASSERT_EQUAL_UINT8(0, cap8[0]);
    TEST_ASSERT_EQUAL_UINT8(0, cap8[1]);
    TEST_ASSERT_EQUAL_UINT8(0, cap8[2]);

    /* Verify 24-bit 0 dB pass-through and positive saturation */
    _cap_data_reset(cap);
    TEST_ESP_OK(esp_codec_dev_set_out_vol(dev, 100));
    for (int i = 0; i < frames; i++) {
        uint8_t s[3] = {0x12, 0x34, 0x40};
        TEST_ESP_OK(esp_codec_dev_write(dev, s, sizeof(s)));
    }
    int last24 = (frames - 1) * 3;
    TEST_ASSERT_EQUAL_UINT8(0x12, cap8[last24]);
    TEST_ASSERT_EQUAL_UINT8(0x34, cap8[last24 + 1]);
    TEST_ASSERT_EQUAL_UINT8(0x40, cap8[last24 + 2]);

    _cap_data_reset(cap);
    esp_codec_dev_vol_map_t curve24[2] = {{0, 0.0f}, {100, 12.0f}};
    esp_codec_dev_vol_curve_t vc24 = {.count = 2, .vol_map = curve24};
    TEST_ESP_OK(esp_codec_dev_set_vol_curve(dev, &vc24));
    TEST_ESP_OK(esp_codec_dev_set_out_vol(dev, 100));
    for (int i = 0; i < frames; i++) {
        uint8_t s[3] = {0x00, 0x00, 0x40};
        TEST_ESP_OK(esp_codec_dev_write(dev, s, sizeof(s)));
    }
    TEST_ASSERT_EQUAL_UINT8(0xFF, cap8[last24]);
    TEST_ASSERT_EQUAL_UINT8(0xFF, cap8[last24 + 1]);
    TEST_ASSERT_EQUAL_UINT8(0x7F, cap8[last24 + 2]);
    TEST_ESP_OK(esp_codec_dev_close(dev));

    /* Verify 8-bit mute and positive saturation */
    esp_codec_dev_sample_info_t fs8 = {
        .bits_per_sample = 8,
        .sample_rate = 48000,
        .channel = 1,
    };
    TEST_ESP_OK(esp_codec_dev_set_out_vol(dev, 0));
    TEST_ESP_OK(esp_codec_dev_open(dev, &fs8));
    int8_t s8_mute = 64;
    cap8[0] = 0x5A;
    _cap_data_reset(cap);
    TEST_ESP_OK(esp_codec_dev_write(dev, &s8_mute, sizeof(s8_mute)));
    TEST_ASSERT_EQUAL_INT(1, cap->written_bytes);
    TEST_ASSERT_EQUAL_INT8(0, (int8_t)cap8[0]);

    _cap_data_reset(cap);
    TEST_ESP_OK(esp_codec_dev_set_out_vol(dev, 100));
    for (int i = 0; i < frames; i++) {
        int8_t s8 = 64;
        TEST_ESP_OK(esp_codec_dev_write(dev, &s8, sizeof(s8)));
    }
    TEST_ASSERT_EQUAL_INT8(INT8_MAX, (int8_t)cap8[frames - 1]);
    TEST_ESP_OK(esp_codec_dev_close(dev));

    esp_codec_dev_delete(dev);
    _cap_data_delete(cap);
}

static int _hw_mock_gpio_setup(int16_t gpio, audio_gpio_dir_t dir, audio_gpio_mode_t mode)
{
    (void)gpio;
    (void)dir;
    (void)mode;
    return ESP_CODEC_DEV_OK;
}

static int _hw_mock_gpio_set(int16_t gpio, bool high)
{
    (void)gpio;
    (void)high;
    return ESP_CODEC_DEV_OK;
}

static void test_sw_vol_curve_zero_count_and_mute_plus_12db(void)
{
    const int frames = SW_VOL_TEST_48K_RAMP_FRAMES + 64;
    sw_vol_capture_data_t *cap = _cap_data_new(frames);

    esp_codec_dev_cfg_t cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = NULL,
        .data_if = &cap->base,
    };
    esp_codec_dev_handle_t dev = esp_codec_dev_new(&cfg);
    TEST_ASSERT_NOT_NULL(dev);

    esp_codec_dev_vol_map_t bad_map = {.vol = 100, .db_value = 0.0f};
    esp_codec_dev_vol_curve_t bad_curve = {.vol_map = &bad_map, .count = 0};
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG, esp_codec_dev_set_vol_curve(dev, &bad_curve));

    esp_codec_dev_vol_map_t boost_map[2] = {
        {.vol = 0, .db_value = -50.0f},
        {.vol = 100, .db_value = 12.0f},
    };
    esp_codec_dev_vol_curve_t boost_curve = {.vol_map = boost_map, .count = 2};
    TEST_ESP_OK(esp_codec_dev_set_vol_curve(dev, &boost_curve));

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .sample_rate = 48000,
        .channel = 1,
    };
    TEST_ESP_OK(esp_codec_dev_open(dev, &fs));
    /* Re-opening with the same format is idempotent; a different format must fail */
    TEST_ESP_OK(esp_codec_dev_open(dev, &fs));
    esp_codec_dev_sample_info_t diff_fs = fs;
    diff_fs.sample_rate = 16000;
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_WRONG_STATE, esp_codec_dev_open(dev, &diff_fs));

    /* +12 dB gain must saturate to INT16_MAX instead of wrapping */
    TEST_ESP_OK(esp_codec_dev_set_out_vol(dev, 100));
    _write_constant_frames(dev, 1, frames, 20000);
    TEST_ASSERT_EQUAL_INT16(INT16_MAX, cap->capture[frames - 1]);

    /* Changing volume while soft-muted must keep output silent until unmuted */
    _cap_data_reset(cap);
    TEST_ESP_OK(esp_codec_dev_set_out_mute(dev, true));
    _write_constant_frames(dev, 1, frames, 20000);
    TEST_ASSERT_EQUAL_INT16(0, cap->capture[frames - 1]);

    TEST_ESP_OK(esp_codec_dev_set_out_vol(dev, 50));
    _cap_data_reset(cap);
    _write_constant_frames(dev, 1, 64, 20000);
    TEST_ASSERT_EQUAL_INT16(0, cap->capture[63]);

    TEST_ESP_OK(esp_codec_dev_set_out_mute(dev, false));
    _cap_data_reset(cap);
    _write_constant_frames(dev, 1, frames, 20000);
    TEST_ASSERT_GREATER_THAN_INT16(0, cap->capture[frames - 1]);

    /* Replacing vol_handler while open must fail; replacing after close succeeds */
    const audio_codec_vol_if_t *sw2 = my_codec_vol_new();
    TEST_ASSERT_NOT_NULL(sw2);
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_WRONG_STATE, esp_codec_dev_set_vol_handler(dev, sw2));
    TEST_ASSERT_FALSE(((my_codec_vol_t *)sw2)->is_open);

    TEST_ESP_OK(esp_codec_dev_close(dev));
    TEST_ESP_OK(esp_codec_dev_set_vol_handler(dev, sw2));
    TEST_ESP_OK(esp_codec_dev_open(dev, &fs));
    TEST_ASSERT_TRUE(((my_codec_vol_t *)sw2)->is_open);
    _cap_data_reset(cap);
    _write_constant_frames(dev, 1, 32, 20000);
    TEST_ASSERT_EQUAL_INT(((my_codec_vol_t *)sw2)->process_len, 32 * (int)sizeof(int16_t));

    TEST_ESP_OK(esp_codec_dev_close(dev));
    TEST_ASSERT_FALSE(((my_codec_vol_t *)sw2)->is_open);
    esp_codec_dev_delete(dev);
    audio_codec_delete_vol_if(sw2);

    /* When codec provides hardware mute, sw_vol still tracks volume curve while muted */
    const audio_codec_ctrl_if_t *hw_ctrl = my_codec_ctrl_new();
    TEST_ASSERT_NOT_NULL(hw_ctrl);
    audio_codec_gpio_if_t hw_gpio = {
        .setup = _hw_mock_gpio_setup,
        .set = _hw_mock_gpio_set,
    };
    my_codec_cfg_t hw_codec_cfg = {
        .ctrl_if = hw_ctrl,
        .gpio_if = &hw_gpio,
    };
    const audio_codec_if_t *hw_codec = my_codec_new(&hw_codec_cfg);
    TEST_ASSERT_NOT_NULL(hw_codec);
    esp_codec_dev_cfg_t hw_dev_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = hw_codec,
        .data_if = &cap->base,
    };
    esp_codec_dev_handle_t hw_dev = esp_codec_dev_new(&hw_dev_cfg);
    TEST_ASSERT_NOT_NULL(hw_dev);
    const audio_codec_vol_if_t *hw_vol = my_codec_vol_new();
    TEST_ASSERT_NOT_NULL(hw_vol);
    TEST_ESP_OK(esp_codec_dev_set_vol_handler(hw_dev, hw_vol));
    TEST_ESP_OK(esp_codec_dev_open(hw_dev, &fs));
    TEST_ESP_OK(esp_codec_dev_set_out_vol(hw_dev, 30));
    TEST_ESP_OK(esp_codec_dev_set_out_mute(hw_dev, true));
    TEST_ASSERT_EQUAL_FLOAT(-35.0f, ((my_codec_vol_t *)hw_vol)->vol_db);
    TEST_ESP_OK(esp_codec_dev_set_out_vol(hw_dev, 40));
    TEST_ASSERT_EQUAL_FLOAT(-30.0f, ((my_codec_vol_t *)hw_vol)->vol_db);
    TEST_ESP_OK(esp_codec_dev_close(hw_dev));
    esp_codec_dev_delete(hw_dev);
    audio_codec_delete_vol_if(hw_vol);
    audio_codec_delete_codec_if(hw_codec);
    audio_codec_delete_ctrl_if(hw_ctrl);

    _cap_data_delete(cap);
}

static void test_sw_vol_unaligned_16bit_and_single_channel_mask_ramp(void)
{
    const int frames = SW_VOL_TEST_16K_RAMP_FRAMES + 16;
    sw_vol_capture_data_t *cap = _cap_data_new(frames);

    esp_codec_dev_cfg_t cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = NULL,
        .data_if = &cap->base,
    };
    esp_codec_dev_handle_t dev = esp_codec_dev_new(&cfg);
    TEST_ASSERT_NOT_NULL(dev);

    /* 2-slot bus with 1 active DMA channel (channel=2, channel_mask=0x01) */
    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16,
        .sample_rate = 16000,
        .channel = 2,
        .channel_mask = 0x01,
    };
    TEST_ESP_OK(esp_codec_dev_open(dev, &fs));
    TEST_ESP_OK(esp_codec_dev_set_out_vol(dev, 60));

    /* Odd-aligned buffer exercises the unaligned 16-bit fallback path on Xtensa */
    uint8_t raw[1 + 2];
    int16_t val = INT16_MAX;
    for (int f = 0; f < frames; f++) {
        memcpy(raw + 1, &val, sizeof(val));
        TEST_ESP_OK(esp_codec_dev_write(dev, raw + 1, sizeof(val)));
    }
    int16_t target = _expected_sample_for_vol(60, INT16_MAX);
    TEST_ASSERT_EQUAL_INT16(target, cap->capture[SW_VOL_TEST_16K_RAMP_FRAMES]);
    TEST_ASSERT_EQUAL_INT16(target, cap->capture[frames - 1]);

    TEST_ESP_OK(esp_codec_dev_close(dev));
    esp_codec_dev_delete(dev);
    _cap_data_delete(cap);
}

TEST_CASE("sw_vol - 24-bit and 32-bit PCM scale and mute accurately", "[mock][api][vol]")
{
    test_sw_vol_32bit_and_24bit_scale_and_mute();
}

TEST_CASE("sw_vol - curve count 0, mute volume preservation, and +12dB saturation", "[mock][api][vol]")
{
    test_sw_vol_curve_zero_count_and_mute_plus_12db();
}

TEST_CASE("sw_vol - unaligned 16-bit and single-channel mask ramp", "[mock][api][vol]")
{
    test_sw_vol_unaligned_16bit_and_single_channel_mask_ramp();
}
