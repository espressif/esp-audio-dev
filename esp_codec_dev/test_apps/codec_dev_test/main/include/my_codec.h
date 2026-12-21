/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdio.h>
#include <string.h>

#include "esp_codec_dev.h"
#include "audio_codec_if.h"
#include "audio_codec_ctrl_if.h"
#include "audio_codec_gpio_if.h"
#include "esp_audio_hw_eq.h"
#include "esp_audio_hw_vad.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Customized codec configuration
 */
typedef struct {
    const audio_codec_ctrl_if_t *ctrl_if;  /*!< Codec control interface
                                                If use i2c can use `audio_codec_new_i2c_ctrl` directly */
    const audio_codec_gpio_if_t *gpio_if;  /*!< GPIO interface to control gpio */
    esp_codec_dev_hw_gain_t      hw_gain;  /*!< Hardware gain, see `esp_codec_dev_vol.h` for details */
} my_codec_cfg_t;

/**
 * @brief  Customized codec control instance
 */
typedef enum {
    MY_CODEC_REG_VOL,       /*!< Register to control volume */
    MY_CODEC_REG_MUTE,      /*!< Register to mute microphone */
    MY_CODEC_REG_MIC_GAIN,  /*!< Register for microphone gain */
    MY_CODEC_REG_MIC_MUTE,  /*!< Register to mute microphone */
    MY_CODEC_REG_SUSPEND,   /*!< Register to suspend codec chip */
    MY_CODEC_REG_MAX,
} my_codec_reg_type_t;

typedef struct {
    audio_codec_ctrl_if_t  base;
    uint8_t                reg[MY_CODEC_REG_MAX];
    bool                   is_open;
} my_codec_ctrl_t;

/**
 * @brief  Customized codec data instance
 */
typedef struct {
    audio_codec_data_if_t        base;
    esp_codec_dev_sample_info_t  fmt;
    int                          read_idx;
    int                          write_idx;
    bool                         is_open;
} my_codec_data_t;

/**
 * @brief  Customized codec volume instance
 */
typedef struct {
    audio_codec_vol_if_t         base;
    esp_codec_dev_sample_info_t  fs;
    int                          shift;
    int                          process_len;
    float                        vol_db;
    bool                         is_open;
} my_codec_vol_t;

#define MY_CODEC_EQ_BAND_MAX  (5)

/* Mock VAD filtered-audio output format. Kept small so tests can hold a frame on the stack, but
 * the numbers stay mutually consistent the way a real driver's must be: frame_bytes covers a
 * whole number of samples of MY_CODEC_VAD_BITS x MY_CODEC_VAD_CHANNELS. */
#define MY_CODEC_VAD_SAMPLE_RATE  (8000)
#define MY_CODEC_VAD_BITS         (16)
#define MY_CODEC_VAD_CHANNELS     (1)
#define MY_CODEC_VAD_FRAME_BYTES  (64)

/**
 * @brief  Mock codec hardware audio processing state for unit tests
 */
typedef struct {
    float                        alc_min_gain;
    float                        alc_max_gain;
    float                        alc_target_gain;
    int                          alc_channel_mask;
    float                        alc_noise_gate;
    float                        drc_min_gain;
    float                        drc_max_gain;
    float                        drc_offset_gain;
    bool                         drc_enabled;
    bool                         line_in_enabled;
    bool                         line_out_enabled;
    float                        auto_mute_noise_gate;
    float                        auto_mute_vol;
    bool                         auto_mute_enabled;
    float                        soft_mute_ramp_rate;
    bool                         soft_mute_enabled;
    bool                         eq_enabled;
    int                          eq_filter_num;
    esp_audio_hw_eq_para_t       eq_band[MY_CODEC_EQ_BAND_MAX];
    esp_audio_hw_vad_cfg_t       vad_cfg;
    bool                         vad_initialized;
    bool                         vad_enabled;
    bool                         vad_output_enabled;
    bool                         vad_has_speech;
    esp_audio_hw_vad_event_cb_t  vad_event_cb;
    void                        *vad_event_arg;
} my_codec_proc_state_t;

/**
 * @brief  Customized codec control interface
 */
const audio_codec_ctrl_if_t *my_codec_ctrl_new(void);

/**
 * @brief  Customized codec data interface
 *         If use i2s for data path can use `audio_codec_new_i2s_data` directly
 */
const audio_codec_data_if_t *my_codec_data_new(void);

/**
 * @brief  Customized codec realization
 */
const audio_codec_if_t *my_codec_new(my_codec_cfg_t *codec_cfg);

/**
 * @brief  Customized volume algorithm
 */
const audio_codec_vol_if_t *my_codec_vol_new(void);

/**
 * @brief  Get mock codec hardware audio processing state
 */
const my_codec_proc_state_t *my_codec_get_proc_state(const audio_codec_if_t *codec_if);

/**
 * @brief  Get mutable mock codec hardware audio processing state
 */
my_codec_proc_state_t *my_codec_get_mutable_proc_state(const audio_hw_base_t *hw_base);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
