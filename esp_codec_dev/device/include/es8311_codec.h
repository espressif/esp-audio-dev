/*
 * SPDX-FileCopyrightText: 2023-2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include "audio_codec_if.h"
#include "audio_codec_hw_cfg.h"
#include "audio_codec_gpio_if.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

#define ES8311_CODEC_DEFAULT_ADDR  (0x30)

/**
 * @brief  ES8311 codec configuration
 *
 * @note  For instances that do not control a PA (such as ADC-only use), leave
 *        `gpio_if = NULL` and `pa_cfg.pa_pin = -1` (when `gpio_if` is non-NULL,
 *        a zero-initialized `pa_pin = 0` drives GPIO0).
 */
typedef struct {
    const audio_codec_ctrl_if_t *ctrl_if;  /*!< Codec Control interface */
    const audio_codec_gpio_if_t *gpio_if;  /*!< Codec GPIO interface (optional; used only for PA control) */
    audio_hw_sys_cfg_t           sys_cfg;  /*!< System clock configuration */
    audio_hw_adc_cfg_t           adc_cfg;  /*!< ADC/Microphone configuration */
    audio_hw_dac_cfg_t           dac_cfg;  /*!< DAC configuration for internal loopback */
    audio_hw_pa_cfg_t            pa_cfg;   /*!< PA configuration */
} es8311_codec_cfg_t;

/**
 * @brief  New ES8311 codec interface
 *
 * @note  When creating a second instance on the same control interface, do not
 *        pass a valid `pa_cfg.pa_pin` with `gpio_if != NULL` while another
 *        instance may have the PA enabled, because setup initializes the PA pin
 *        to its disabled level.
 *
 * @param[in]  codec_cfg  ES8311 codec configuration
 *
 * @return
 *       - NULL    Fail to new ES8311 codec interface
 *       - Others  ES8311 codec interface
 */
const audio_codec_if_t *es8311_codec_new(es8311_codec_cfg_t *codec_cfg);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
