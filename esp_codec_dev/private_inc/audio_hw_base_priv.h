/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include "audio_hw_base.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

/**
 * @brief  Open a codec hardware base interface
 *
 * @param[in]  h  Codec hardware base interface
 *
 * @return
 *       - ESP_CODEC_DEV_OK           On success
 *       - ESP_CODEC_DEV_INVALID_ARG  h is NULL
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not support this operation
 */
int audio_hw_open(const audio_hw_base_t *h);

/**
 * @brief  Check whether a codec hardware base interface is open
 *
 * @param[in]  h  Codec hardware base interface
 *
 * @return
 *       - true   The codec hardware base interface is open
 *       - false  h is NULL, the operation is unsupported, or the codec is closed
 */
bool audio_hw_is_open(const audio_hw_base_t *h);

/**
 * @brief  Set sample information on a codec hardware base interface
 *
 * @param[in]  h     Codec hardware base interface
 * @param[in]  fs    Sample information; caller retains ownership
 * @param[in]  type  Direction mask: IN / OUT / IN_OUT
 *
 * @return
 *       - ESP_CODEC_DEV_OK           On success
 *       - ESP_CODEC_DEV_INVALID_ARG  h or fs is NULL
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not support this operation
 */
int audio_hw_set_fs(const audio_hw_base_t *h, esp_codec_dev_sample_info_t *fs, esp_codec_dev_type_t type);

/**
 * @brief  Write one codec register
 *
 * @param[in]  h      Codec hardware base interface
 * @param[in]  reg    Register address
 * @param[in]  value  Register value
 *
 * @return
 *       - ESP_CODEC_DEV_OK           On success
 *       - ESP_CODEC_DEV_INVALID_ARG  h is NULL
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not support this operation
 */
int audio_hw_set_reg(const audio_hw_base_t *h, int reg, int value);

/**
 * @brief  Read one codec register
 *
 * @param[in]   h      Codec hardware base interface
 * @param[in]   reg    Register address
 * @param[out]  value  Register value
 *
 * @return
 *       - ESP_CODEC_DEV_OK           On success
 *       - ESP_CODEC_DEV_INVALID_ARG  h or value is NULL
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not support this operation
 */
int audio_hw_get_reg(const audio_hw_base_t *h, int reg, int *value);

/**
 * @brief  Dump codec registers
 *
 * @param[in]  h  Codec hardware base interface
 *
 * @return
 *       - ESP_CODEC_DEV_OK           On success
 *       - ESP_CODEC_DEV_INVALID_ARG  h is NULL
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not support this operation
 */
int audio_hw_dump_reg(const audio_hw_base_t *h);

/**
 * @brief  Close a codec hardware base interface
 *
 * @param[in]  h  Codec hardware base interface
 *
 * @return
 *       - ESP_CODEC_DEV_OK           On success
 *       - ESP_CODEC_DEV_INVALID_ARG  h is NULL
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not support this operation
 */
int audio_hw_close(const audio_hw_base_t *h);

/**
 * @brief  Get supported data order information
 *
 * @param[in]   h           Codec hardware base interface
 * @param[out]  order_list  Supported data order information list
 * @param[out]  list_size   Number of entries in order_list
 *
 * @return
 *       - ESP_CODEC_DEV_OK           On success
 *       - ESP_CODEC_DEV_INVALID_ARG  h, order_list, or list_size is NULL
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not support this operation
 */
int audio_hw_get_order_list(const audio_hw_base_t *h, const esp_codec_dev_device_map_info_t **order_list, int *list_size);

/**
 * @brief  Get ADC channel labels
 *
 * @param[in]   h      Codec hardware base interface
 * @param[out]  label  ADC label string owned by the codec driver
 *
 * @return
 *       - ESP_CODEC_DEV_OK           On success
 *       - ESP_CODEC_DEV_INVALID_ARG  h or label is NULL
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not support this operation
 */
int audio_hw_get_adc_label(const audio_hw_base_t *h, const char **label);

/**
 * @brief  Get codec device capabilities
 *
 * @param[in]      h         Codec hardware base interface
 * @param[in]      dev_type  Codec device type
 * @param[out]     caps      Capability array to fill, or NULL to query count only
 * @param[in,out]  count     Input capacity of caps; output capability count
 *
 * @return
 *       - ESP_CODEC_DEV_OK           On success
 *       - ESP_CODEC_DEV_INVALID_ARG  h or count is NULL, or *count is negative
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not support this operation
 */
int audio_hw_get_caps(const audio_hw_base_t *h, esp_codec_dev_type_t dev_type,
                      esp_codec_dev_capability_t *caps, int *count);

/**
 * @brief  Cache committed bus clock geometry before set_fs
 *
 *         Optional. Passing NULL clears previously cached clock information.
 *         Must not program codec registers; set_fs consumes the cache.
 *         clk_info is valid only for this call; the driver must copy if it stores it.
 *
 * @note  This operation is non-ISR-safe and must be externally serialized with set_fs.
 *         When the codec leaves set_sysclk as NULL, the wrapper returns success.
 *
 * @param[in]  h         Codec hardware base
 * @param[in]  clk_info  Clock inputs derived from committed bus, or NULL to clear; caller retains ownership
 *
 * @return
 *       - ESP_CODEC_DEV_OK           Cached, cleared, or skipped because the codec has no callback
 *       - ESP_CODEC_DEV_INVALID_ARG  h is NULL or clk_info fields are invalid
 *       - ESP_CODEC_DEV_WRONG_STATE  Codec is not open
 */
int audio_hw_set_sysclk(const audio_hw_base_t *h, const esp_codec_dev_sys_clk_info_t *clk_info);

/**
 * @brief  Set ADC channel labels while the ADC path is disabled
 *
 *         Optional. The codec must copy @p label before returning.
 *
 * @note  This operation is non-ISR-safe. When the codec leaves set_adc_label as
 *         NULL, the wrapper returns ESP_CODEC_DEV_NOT_SUPPORT.
 *
 * @param[in]  h      Codec hardware base
 * @param[in]  label  Non-empty ADC label list; caller retains ownership
 *
 * @return
 *       - ESP_CODEC_DEV_OK           Label stored
 *       - ESP_CODEC_DEV_INVALID_ARG  h or label is NULL, or label is invalid
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not support this operation
 *       - ESP_CODEC_DEV_WRONG_STATE  ADC path is enabled
 */
int audio_hw_set_adc_label(const audio_hw_base_t *h, const char *label);

/**
 * @brief  Get the codec's default MCLK multiple for a sample format
 *
 *         Optional. Called when `fs->mclk_multiple` is 0 so codecs with non-256
 *         MCLK constraints can supply their own default multiple.
 *
 * @param[in]   h              Codec hardware base
 * @param[in]   fs             Sample information to resolve MCLK multiple for
 * @param[out]  mclk_multiple  Resolved MCLK multiple (> 0)
 *
 * @return
 *       - ESP_CODEC_DEV_OK           Resolved MCLK multiple written to @p mclk_multiple
 *       - ESP_CODEC_DEV_INVALID_ARG  h, fs, or mclk_multiple is NULL
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not implement `get_mclk_multiple` or rejects @p fs
 */
int audio_hw_get_mclk_multiple(const audio_hw_base_t *h, const esp_codec_dev_sample_info_t *fs, int *mclk_multiple);

/**
 * @brief  Get I2S bus requirements from the codec
 *
 *         Optional. Allows a codec (e.g. ES8389 in high-rate no_mclk mode) to declare
 *         I2S bus constraints (such as minimum total frame width) before the I2S bus
 *         planner commits slot widths.
 *
 * @param[in]   h         Codec hardware base
 * @param[in]   fs        Sample information to inspect
 * @param[in]   dev_type  Target direction(s) (IN, OUT, or IN_OUT)
 * @param[out]  req       Zero-initialized buffer filled with the codec's I2S requirements
 *
 * @return
 *       - ESP_CODEC_DEV_OK           Requirements written to @p req
 *       - ESP_CODEC_DEV_INVALID_ARG  h, fs, req is NULL, or dev_type has no direction bit
 *       - ESP_CODEC_DEV_NOT_SUPPORT  The codec does not implement `get_i2s_req` or rejects @p fs
 */
int audio_hw_get_i2s_req(const audio_hw_base_t *h, const esp_codec_dev_sample_info_t *fs,
                         esp_codec_dev_type_t dev_type, esp_codec_dev_i2s_req_t *req);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
