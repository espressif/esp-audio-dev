/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "audio_codec_if.h"
#include "audio_codec_data_if.h"
#include "audio_codec_vol_if.h"
#include "esp_codec_dev_types.h"
#include "esp_codec_dev_vol.h"
#include "codec_dev_mirror.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

#define CODEC_DEV_VOL_TRANSITION_MS         (50)
#define CODEC_DEV_ORDER_TABLE_UNLOADED      (-1)
#define ESP_CODEC_DEV_ADC_CHANNEL_MAX       (4)
#define ESP_CODEC_DEV_ALL_ADC_CHANNEL_MASK  ((1U << ESP_CODEC_DEV_ADC_CHANNEL_MAX) - 1U)
#define ESP_CODEC_DEV_DAC_CHANNEL_MAX       (2)
#define ESP_CODEC_DEV_ALL_DAC_CHANNEL_MASK  ((1U << ESP_CODEC_DEV_DAC_CHANNEL_MAX) - 1U)

/**
 * @brief  Internal codec device instance
 *
 *         An IN_OUT handle shares one sample format, and playback is at most 2 channels, so its frame is
 *         always 2 slots where the codec slot mapping is identity and both directions resolve to the same
 *         memory layout. One order pair therefore covers every handle type; open() asserts the premise.
 */
typedef struct codec_dev_s {
    const audio_codec_if_t      *codec_if;                                    /*!< Codec interface */
    const audio_codec_data_if_t *data_if;                                     /*!< Data interface */
    const audio_codec_vol_if_t  *sw_vol;                                      /*!< Software volume interface */
    esp_codec_dev_type_t         dev_caps;                                    /*!< Opened device directions */
    esp_codec_dev_type_t         pending_disable;                             /*!< Data directions to retry on close */
    bool                         input_opened;                                /*!< True when input is open */
    bool                         output_opened;                               /*!< True when output is open */
    int                          volume;                                      /*!< Cached output volume */
    float                        mic_ch_gain[ESP_CODEC_DEV_ADC_CHANNEL_MAX];  /*!< Cached per-channel input gain */
    bool                         muted;                                       /*!< Cached output mute */
    bool                         mic_muted;                                   /*!< Cached input mute */
    bool                         sw_vol_alloced;                              /*!< True when sw_vol was allocated by this handle */
    esp_codec_dev_vol_curve_t    vol_curve;                                   /*!< Volume curve */
    bool                         disable_when_closed;                         /*!< Disable hardware when close() is called */
    esp_codec_dev_channel_map_t  set_map;                                     /*!< Requested memory map */
    esp_codec_dev_channel_map_t  cur_map;                                     /*!< Current hardware/DMA memory map */
    esp_codec_dev_sample_info_t  fs;                                          /*!< Application sample format */
    esp_codec_dev_i2s_req_t      i2s_req;                                     /*!< Active I2S bus requirements requested by codec */
    int                          req_mclk_multiple;                           /*!< Normalized requested MCLK multiple before bus alignment */
    codec_dev_mirror_handle_t    mirror;                                      /*!< Optional input mirror */

    /* A registered map query always has a resolve callback, so it carries its own validity.
       Its ctx is the device itself; the registered direction is encoded by the callback. */
    esp_codec_dev_map_query_t  in_map_query;   /*!< Input map query */
    esp_codec_dev_map_query_t  out_map_query;  /*!< Output map query */

    /* order_row_count is CODEC_DEV_ORDER_TABLE_UNLOADED until queried, then 0 for an empty table. */
    const esp_codec_dev_device_map_info_t *order_rows;       /*!< Cached codec order table; not owned */
    int                                    order_row_count;  /*!< Cached order-table row count */
} codec_dev_t;

/**
 * @brief  Convert an I2S mode to a log string
 */
static inline const char *codec_dev_i2s_mode_name(esp_codec_dev_i2s_mode_t mode)
{
    switch (mode) {
        case ESP_CODEC_DEV_I2S_MODE_NONE:
            return "NONE";
        case ESP_CODEC_DEV_I2S_MODE_DEFAULT:
            return "DEFAULT";
        case ESP_CODEC_DEV_I2S_MODE_STD_PHILIPS:
            return "STD_PHILIPS";
        case ESP_CODEC_DEV_I2S_MODE_TDM_PHILIPS:
            return "TDM_PHILIPS";
        case ESP_CODEC_DEV_I2S_MODE_PDM_TX:
            return "PDM_TX";
        case ESP_CODEC_DEV_I2S_MODE_PDM_RX:
            return "PDM_RX";
        case ESP_CODEC_DEV_I2S_MODE_MAX:
            return "MAX";
        default:
            return "UNKNOWN";
    }
}

/**
 * @brief  Push committed I2S bus clock geometry into the codec
 *
 *         Clears any previous cache, then derives sample_rate, mclk_hz, bclk_hz, and
 *         total_slot from get_bus_info() into set_sysclk when that callback exists.
 *         mclk_hz is sample_rate * mclk_multiple; bclk_hz is sample_rate * total_frame_bits.
 *
 * @param[in]  dev  Codec device instance
 *
 * @return
 *       - ESP_CODEC_DEV_OK           Cached, skipped, or codec has no set_sysclk
 *       - ESP_CODEC_DEV_INVALID_ARG  Clock callback rejected the converted bus
 *       - ESP_CODEC_DEV_NOT_SUPPORT  Committed bus fields are invalid
 *       - Other                      Propagated from get_bus_info or set_sysclk
 */
int codec_dev_apply_sysclk(codec_dev_t *dev);

/**
 * @brief  Validate and fill default fields of a sample format for a codec device
 *
 * @param[in]      dev  Codec device instance (optional, used to query codec default MCLK multiple)
 * @param[in,out]  fs   Sample format to validate and fill
 *
 * @return
 *       - true   Sample format is valid
 *       - false  Sample format is invalid
 */
bool codec_dev_verify_fs_para(codec_dev_t *dev, esp_codec_dev_sample_info_t *fs);

/** Query the running I2S format. NOT_FOUND means idle or a different data backend. */
int codec_dev_i2s_get_active_fmt(const audio_codec_data_if_t *data, esp_codec_dev_sample_info_t *fs);

/** Cache codec I2S bus requirements on an I2S data backend before set_fmt(). */
int codec_dev_i2s_set_req(const audio_codec_data_if_t *data, esp_codec_dev_type_t dir,
                          const esp_codec_dev_i2s_req_t *req,
                          esp_codec_dev_i2s_req_t *applied_req);

/** Push the codec's I2S bus requirements (if any) to the data backend. */
int codec_dev_apply_i2s_req(codec_dev_t *dev, const esp_codec_dev_sample_info_t *fs);

/** Save only a failed data shutdown for a subsequent close(). */
int codec_dev_disable_data(codec_dev_t *dev, esp_codec_dev_type_t dir);

/**
 * @brief  Re-apply cached volume, gain, and mute after a format change
 *
 * @param[in]  dev  Codec device instance
 *
 * @return
 *       - ESP_CODEC_DEV_OK  On success (optional unsupported controls ignored)
 *       - Other             First hardware/driver error encountered
 */
int codec_dev_apply_vol_mute(codec_dev_t *dev);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
