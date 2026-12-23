/*
 * SPDX-FileCopyrightText: 2025-2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "esp_log.h"
#include "audio_codec_ctrl_ref.h"

#include "es8389_reg.h"
#include "es8389_codec.h"
#include "audio_codec_adc_label.h"
#include "es_common.h"
#include "codec_reg_dump.h"

static const char *TAG = "ES8389";

#define ES8389_NO_MCLK_LEGACY_FRAME_MUL  (4)

/**
 * @brief  ES8389 codec driver instance
 */
typedef struct {
    audio_codec_if_t              base;                                   /*!< Codec interface vtable container */
    audio_hw_adc_if_t             adc_ops;                                /*!< ADC operation callbacks */
    audio_hw_dac_if_t             dac_ops;                                /*!< DAC operation callbacks */
    es8389_codec_cfg_t            cfg;                                    /*!< Board configuration snapshot */
    float                         hw_gain;                                /*!< Cached hardware gain in dB */
    bool                          is_open;                                /*!< True after open completes */
    bool                          adc_enabled;                            /*!< True when ADC path is running */
    bool                          dac_enabled;                            /*!< True when DAC path is running */
    bool                          use_mclk;                               /*!< True when external MCLK is used */
    bool                          dac_ref_enabled;                        /*!< True when DAC reference is enabled */
    esp_codec_dev_sys_clk_info_t  clk_info;                               /*!< Cached bus clock; sample_rate 0 means empty */
    char                          adc_label[AUDIO_HW_ADC_LABEL_MAX_LEN];  /*!< ADC label for multi-instance routing */
} audio_codec_es8389_t;

/**
 * @brief  ES8389 clock coefficient table entry
 */
typedef struct {
    uint16_t  Ratio;    /*!< MCLK-to-LRCK ratio */
    uint32_t  MCLK;     /*!< MCLK frequency in Hz */
    uint32_t  LRCK;     /*!< LRCK sample rate in Hz */
    uint8_t   Reg0x04;  /*!< Register 0x04 value */
    uint8_t   Reg0x05;  /*!< Register 0x05 value */
    uint8_t   Reg0x06;  /*!< Register 0x06 value */
    uint8_t   Reg0x07;  /*!< Register 0x07 value */
    uint8_t   Reg0x08;  /*!< Register 0x08 value */
    uint8_t   Reg0x09;  /*!< Register 0x09 value */
    uint8_t   Reg0x0A;  /*!< Register 0x0A value */
    uint8_t   Reg0x0F;  /*!< Register 0x0F value */
    uint8_t   Reg0x11;  /*!< Register 0x11 value */
    uint8_t   Reg0x21;  /*!< Register 0x21 value */
    uint8_t   Reg0x22;  /*!< Register 0x22 value */
    uint8_t   Reg0x26;  /*!< Register 0x26 value */
    uint8_t   Reg0x30;  /*!< Register 0x30 value */
    uint8_t   Reg0x41;  /*!< Register 0x41 value */
    uint8_t   Reg0x42;  /*!< Register 0x42 value */
    uint8_t   Reg0x43;  /*!< Register 0x43 value */
    uint8_t   Reg0xF0;  /*!< Register 0xF0 value */
    uint8_t   Reg0xF1;  /*!< Register 0xF1 value */
    uint8_t   Reg0x16;  /*!< Register 0x16 value */
    uint8_t   Reg0x18;  /*!< Register 0x18 value */
    uint8_t   Reg0x19;  /*!< Register 0x19 value */
} es8389_coeff_div_t;

/* codec hifi mclk clock divider coefficients */

static const es8389_coeff_div_t coeff_div[] = {
    //	Ratio	Freq MCLK	FreqLRCK,Reg0x04,Reg0x05,Reg0x06,Reg0x07,Reg0x08,Reg0x09,Reg0x0A,Reg0x0F,Reg0x11,Reg0x21,Reg0x22,Reg0x26,Reg0x30,Reg0x41,Reg0x42,Reg0x43,Reg0xF0,Reg0xF1,Reg0x16,Reg0x18,Reg0x19
    {32, 256000, 8000, 0x00, 0x57, 0x84, 0xD0, 0x03, 0xC1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {36, 288000, 8000, 0x00, 0x55, 0x84, 0xD0, 0x01, 0xC1, 0x90, 0x00, 0x00, 0x23, 0x8F, 0xB7, 0xC0, 0x1F, 0x8F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {48, 384000, 8000, 0x02, 0x5F, 0x04, 0xC0, 0x03, 0xC1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {64, 512000, 8000, 0x00, 0x4D, 0x24, 0xC0, 0x03, 0xD1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {72, 576000, 8000, 0x00, 0x45, 0x24, 0xC0, 0x01, 0xD1, 0x90, 0x00, 0x00, 0x23, 0x8F, 0xB7, 0xC0, 0x1F, 0x8F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {96, 768000, 8000, 0x02, 0x57, 0x84, 0xD0, 0x03, 0xC1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {128, 1024000, 8000, 0x00, 0x45, 0x04, 0xD0, 0x03, 0xC1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {192, 1536000, 8000, 0x02, 0x4D, 0x24, 0xC0, 0x03, 0xD1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {256, 2048000, 8000, 0x01, 0x45, 0x04, 0xD0, 0x03, 0xC1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {288, 2304000, 8000, 0x01, 0x51, 0x00, 0xC0, 0x01, 0xC1, 0x90, 0x00, 0x00, 0x23, 0x8F, 0xB7, 0xC0, 0x1F, 0x8F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {384, 3072000, 8000, 0x02, 0x45, 0x04, 0xD0, 0x03, 0xC1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {512, 4096000, 8000, 0x00, 0x41, 0x04, 0xE0, 0x00, 0xD1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {768, 6144000, 8000, 0x05, 0x45, 0x04, 0xD0, 0x03, 0xC1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {1024, 8192000, 8000, 0x01, 0x41, 0x06, 0xE0, 0x00, 0xD1, 0xB0, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {1536, 12288000, 8000, 0x02, 0x41, 0x04, 0xE0, 0x00, 0xD1, 0xB0, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {1625, 13000000, 8000, 0x40, 0x6E, 0x05, 0xC8, 0x01, 0xC2, 0x90, 0x40, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0x63, 0x95, 0x00, 0x12, 0x00, 0x09, 0x19, 0x07},
    {2048, 16384000, 8000, 0x03, 0x44, 0x01, 0xC0, 0x00, 0xD2, 0x80, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {2304, 18432000, 8000, 0x11, 0x45, 0x25, 0xF0, 0x00, 0xD1, 0xB0, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {3072, 24576000, 8000, 0x05, 0x44, 0x01, 0xC0, 0x00, 0xD2, 0x80, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {32, 512000, 16000, 0x00, 0x55, 0x84, 0xD0, 0x01, 0xC1, 0x90, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {36, 576000, 16000, 0x00, 0x55, 0x84, 0xD0, 0x01, 0xC1, 0x90, 0x00, 0x00, 0x23, 0x8F, 0xB7, 0xC0, 0x1F, 0x8F, 0x01, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {48, 768000, 16000, 0x02, 0x57, 0x04, 0xC0, 0x01, 0xC1, 0x90, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {50, 800000, 16000, 0x00, 0x7E, 0x01, 0xD9, 0x00, 0xC2, 0x80, 0x00, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0xC7, 0x95, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {64, 1024000, 16000, 0x00, 0x45, 0x24, 0xC0, 0x01, 0xD1, 0x90, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {72, 1152000, 16000, 0x00, 0x45, 0x24, 0xC0, 0x01, 0xD1, 0x90, 0x00, 0x00, 0x23, 0x8F, 0xB7, 0xC0, 0x1F, 0x8F, 0x01, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {96, 1536000, 16000, 0x02, 0x55, 0x84, 0xD0, 0x01, 0xC1, 0x90, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {128, 2048000, 16000, 0x00, 0x51, 0x04, 0xD0, 0x01, 0xC1, 0x90, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {144, 2304000, 16000, 0x00, 0x51, 0x00, 0xC0, 0x01, 0xC1, 0x90, 0x00, 0x00, 0x23, 0x8F, 0xB7, 0xC0, 0x1F, 0x8F, 0x01, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {192, 3072000, 16000, 0x02, 0x65, 0x25, 0xE0, 0x00, 0xE1, 0x90, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {256, 4096000, 16000, 0x00, 0x41, 0x04, 0xC0, 0x01, 0xD1, 0x90, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {300, 4800000, 16000, 0x02, 0x66, 0x01, 0xD9, 0x00, 0xC2, 0x80, 0x00, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0xC7, 0x95, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {384, 6144000, 16000, 0x02, 0x51, 0x04, 0xD0, 0x01, 0xC1, 0x90, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {512, 8192000, 16000, 0x01, 0x41, 0x04, 0xC0, 0x01, 0xD1, 0x90, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {750, 12000000, 16000, 0x0E, 0x7E, 0x01, 0xC9, 0x00, 0xC2, 0x80, 0x40, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0xC7, 0x95, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {768, 12288000, 16000, 0x02, 0x41, 0x04, 0xC0, 0x01, 0xD1, 0x90, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {1024, 16384000, 16000, 0x03, 0x41, 0x04, 0xC0, 0x01, 0xD1, 0x90, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {1152, 18432000, 16000, 0x08, 0x51, 0x04, 0xD0, 0x01, 0xC1, 0x90, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {1200, 19200000, 16000, 0x0B, 0x66, 0x01, 0xD9, 0x00, 0xC2, 0x80, 0x40, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0xC7, 0x95, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {1500, 24000000, 16000, 0x0E, 0x26, 0x01, 0xD9, 0x00, 0xC2, 0x80, 0xC0, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0xC7, 0x95, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {1536, 24576000, 16000, 0x05, 0x41, 0x04, 0xC0, 0x01, 0xD1, 0x90, 0xC0, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0xFF, 0x7F, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {1625, 26000000, 16000, 0x40, 0x6E, 0x05, 0xC8, 0x01, 0xC2, 0x90, 0xC0, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0x63, 0x95, 0x00, 0x12, 0x00, 0x12, 0x31, 0x0E},
    {32, 768000, 24000, 0x00, 0x45, 0xA4, 0xD0, 0x10, 0xD1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x1A, 0x49, 0x14},
    {64, 1536000, 24000, 0x00, 0x51, 0x00, 0xC0, 0x10, 0xC1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x1A, 0x49, 0x14},
    {128, 3072000, 24000, 0x00, 0x41, 0x04, 0xD0, 0x10, 0xD1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x1A, 0x49, 0x14},
    {256, 6144000, 24000, 0x01, 0x41, 0x04, 0xD0, 0x10, 0xD1, 0x80, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x1A, 0x49, 0x14},
    {384, 9216000, 24000, 0x02, 0x41, 0x04, 0xD0, 0x10, 0xD1, 0x80, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x1A, 0x49, 0x14},
    {512, 12288000, 24000, 0x03, 0x41, 0x04, 0xD0, 0x10, 0xD1, 0x80, 0xC0, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x1A, 0x49, 0x14},
    {800, 19200000, 24000, 0x07, 0x66, 0x01, 0xD9, 0x00, 0xC2, 0x80, 0x40, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0xC7, 0x95, 0x00, 0x12, 0x00, 0x1A, 0x49, 0x14},
    {600, 19200000, 32000, 0x05, 0x46, 0x01, 0xD8, 0x10, 0xD2, 0x80, 0x40, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0x63, 0x95, 0x00, 0x12, 0x00, 0x23, 0x61, 0x1B},
    {32, 1411200, 44100, 0x00, 0x45, 0xA4, 0xD0, 0x10, 0xD1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {64, 2822400, 44100, 0x00, 0x51, 0x00, 0xC0, 0x10, 0xC1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {128, 5644800, 44100, 0x00, 0x41, 0x04, 0xD0, 0x10, 0xD1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {256, 11289600, 44100, 0x01, 0x41, 0x04, 0xD0, 0x10, 0xD1, 0x80, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {512, 22579200, 44100, 0x03, 0x41, 0x04, 0xD0, 0x10, 0xD1, 0x80, 0xC0, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {32, 1536000, 48000, 0x00, 0x45, 0xA4, 0xD0, 0x10, 0xD1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {48, 2304000, 48000, 0x02, 0x55, 0x04, 0xC0, 0x10, 0xC1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {50, 2400000, 48000, 0x00, 0x76, 0x01, 0xC8, 0x10, 0xC2, 0x80, 0x00, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0x63, 0x95, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {64, 3072000, 48000, 0x00, 0x51, 0x04, 0xC0, 0x10, 0xC1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {100, 4800000, 48000, 0x00, 0x46, 0x01, 0xD8, 0x10, 0xD2, 0x80, 0x00, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0x63, 0x95, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {125, 6000000, 48000, 0x04, 0x6E, 0x05, 0xC8, 0x10, 0xC2, 0x80, 0x00, 0x01, 0x18, 0x95, 0xD0, 0xC0, 0x63, 0x95, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {128, 6144000, 48000, 0x00, 0x41, 0x04, 0xD0, 0x10, 0xD1, 0x80, 0x00, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {200, 9600000, 48000, 0x01, 0x46, 0x01, 0xD8, 0x10, 0xD2, 0x80, 0x00, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0x63, 0x95, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {250, 12000000, 48000, 0x04, 0x76, 0x01, 0xC8, 0x10, 0xC2, 0x80, 0x40, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0x63, 0x95, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {256, 12288000, 48000, 0x01, 0x41, 0x04, 0xD0, 0x10, 0xD1, 0x80, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {384, 18432000, 48000, 0x02, 0x41, 0x04, 0xD0, 0x10, 0xD1, 0x80, 0x40, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {400, 19200000, 48000, 0x03, 0x46, 0x01, 0xD8, 0x10, 0xD2, 0x80, 0x40, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0x63, 0x95, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {500, 24000000, 48000, 0x04, 0x46, 0x01, 0xD8, 0x10, 0xD2, 0x80, 0xC0, 0x00, 0x18, 0x95, 0xD0, 0xC0, 0x63, 0x95, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {512, 24576000, 48000, 0x03, 0x41, 0x04, 0xD0, 0x10, 0xD1, 0x80, 0xC0, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {800, 38400000, 48000, 0x18, 0x45, 0x04, 0xC0, 0x10, 0xC1, 0x80, 0xC0, 0x00, 0x1F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x00, 0x12, 0x00, 0x35, 0x91, 0x28},
    {128, 11289600, 88200, 0x00, 0x50, 0x00, 0xC0, 0x10, 0xC1, 0x80, 0x40, 0x00, 0x9F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x80, 0x12, 0xC0, 0x32, 0x89, 0x25},
    {64, 6144000, 96000, 0x00, 0x41, 0x00, 0xD0, 0x10, 0xD1, 0x80, 0x00, 0x00, 0x9F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x80, 0x12, 0xC0, 0x35, 0x91, 0x28},
    {96, 9216000, 96000, 0x02, 0x43, 0x00, 0xC0, 0x10, 0xC0, 0x80, 0x00, 0x00, 0x9F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x80, 0x12, 0xC0, 0x35, 0x91, 0x28},
    {256, 24576000, 96000, 0x00, 0x40, 0x00, 0xC0, 0x10, 0xC1, 0x80, 0xC0, 0x00, 0x9F, 0x7F, 0xBF, 0xC0, 0x7F, 0x7F, 0x80, 0x12, 0xC0, 0x35, 0x91, 0x28},
    {64, 12288000, 192000, 0x00, 0x41, 0x00, 0xC0, 0x18, 0xC1, 0x80, 0x00, 0x00, 0x8F, 0x7F, 0xEF, 0xC0, 0x7F, 0x7F, 0x80, 0x12, 0xC0, 0x3F, 0xF9, 0x3F},
    {128, 24576000, 192000, 0x00, 0x50, 0x00, 0xC0, 0x18, 0xC1, 0x81, 0xC0, 0x00, 0x8F, 0x7F, 0xEF, 0xC0, 0x3F, 0x7F, 0x80, 0x12, 0xC0, 0x3F, 0xF9, 0x3F},
    {50, 400000, 8000, 0x00, 0x75, 0x05, 0xC8, 0x01, 0xC1, 0x90, 0x10, 0x00, 0x18, 0xC7, 0xD0, 0xC0, 0x8F, 0xC7, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {600, 4800000, 8000, 0x05, 0x65, 0x25, 0xF9, 0x00, 0xD1, 0x90, 0x10, 0x00, 0x18, 0xC7, 0xD0, 0xC0, 0x8F, 0xC7, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {1500, 12000000, 8000, 0x0E, 0x25, 0x25, 0xE8, 0x00, 0xD1, 0x90, 0x40, 0x00, 0x31, 0xC7, 0xC5, 0x00, 0x8F, 0xC7, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {2400, 19200000, 8000, 0x0B, 0x01, 0x00, 0xD0, 0x00, 0xD1, 0x80, 0x90, 0x00, 0x31, 0xC7, 0xC5, 0x00, 0xC7, 0xC7, 0x00, 0x12, 0x00, 0x09, 0x19, 0x07},
    {3000, 24000000, 8000, 0x0E, 0x24, 0x05, 0xD0, 0x00, 0xC2, 0x80, 0xC0, 0x00, 0x31, 0xC7, 0xC5, 0x00, 0x8F, 0xC7, 0x01, 0x12, 0x00, 0x09, 0x19, 0x07},
    {3250, 26000000, 8000, 0x40, 0x05, 0xA4, 0xC0, 0x00, 0xD1, 0x80, 0xD0, 0x00, 0x31, 0xC7, 0xC5, 0x00, 0xC7, 0xC7, 0x00, 0x12, 0x00, 0x09, 0x19, 0x07},
};

static const esp_codec_dev_vol_range_t vol_range = {
    .min_vol = {
        .vol = 0x0,
        .db_value = -95.5,
    },
    .max_vol = {
        .vol = 0xFF,
        .db_value = 32.0,
    },
};

/* TDM frames group the odd channels ahead of the even ones, whatever the frame is wide. Rows past
   the converter count describe where the channels sit in that frame, not extra converters. */
static const esp_codec_dev_device_map_info_t order_info[] = {
    {ESP_CODEC_DEV_I2S_MODE_STD_PHILIPS, 2, {.value = ESP_CODEC_DEV_CHANNEL_MAP_2CH(1, 2)}},
    {ESP_CODEC_DEV_I2S_MODE_TDM_PHILIPS, 2, {.value = ESP_CODEC_DEV_CHANNEL_MAP_2CH(1, 2)}},
    {ESP_CODEC_DEV_I2S_MODE_TDM_PHILIPS, 4, {.value = ESP_CODEC_DEV_CHANNEL_MAP_4CH(1, 3, 2, 4)}},
    {ESP_CODEC_DEV_I2S_MODE_TDM_PHILIPS, 6, {.value = ESP_CODEC_DEV_CHANNEL_MAP_6CH(1, 3, 5, 2, 4, 6)}},
    {ESP_CODEC_DEV_I2S_MODE_TDM_PHILIPS, 8, {.value = ESP_CODEC_DEV_CHANNEL_MAP_8CH(1, 3, 5, 7, 2, 4, 6, 8)}},
};

static const uint8_t es8389_cap_bits[] = {16, 24, 32};

static const uint32_t es8389_cap_rates[] = {
    8000, 16000, 24000, 32000, 44100, 48000, 88200, 96000, 192000,
};

static int es8389_write_reg(audio_codec_es8389_t *codec, int reg, int value)
{
    const audio_codec_ctrl_if_t *ctrl_if = codec->base.ctrl_if;
    return ctrl_if->write_reg(ctrl_if, reg, 1, &value, 1);
}

static int es8389_read_reg(audio_codec_es8389_t *codec, int reg, int *value)
{
    *value = 0;
    const audio_codec_ctrl_if_t *ctrl_if = codec->base.ctrl_if;
    return ctrl_if->read_reg(ctrl_if, reg, 1, value, 1);
}

static int es8389_update_bits(audio_codec_es8389_t *codec, uint8_t reg_addr, uint8_t mask, uint8_t val)
{
    int reg_val = 0;
    int ret = ESP_CODEC_DEV_OK;

    ret |= es8389_read_reg(codec, reg_addr, &reg_val);
    if (ret != ESP_CODEC_DEV_OK) {
        return ESP_CODEC_DEV_READ_FAIL;
    }
    reg_val &= ~mask;
    reg_val |= (val & mask);
    ret |= es8389_write_reg(codec, reg_addr, reg_val);
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static uint8_t es8389_pga_gain_byte(es8389_mic_gain_t gain_db, uint8_t mode, uint8_t reverse)
{
    return (uint8_t)(((reverse & 1u) << 7) | ((mode & 7u) << 4) | ((uint8_t)gain_db & 0x0Fu));
}

static es8389_mic_gain_t es8389_float_db_to_mic_gain_enum(float db)
{
    es8389_mic_gain_t gain_db = ES8389_MIC_GAIN_MIN;
    if (db < 3) {
        gain_db = ES8389_MIC_GAIN_0DB;
    } else if (db < 6) {
        gain_db = ES8389_MIC_GAIN_3_5DB;
    } else if (db < 9) {
        gain_db = ES8389_MIC_GAIN_6_5DB;
    } else if (db < 12) {
        gain_db = ES8389_MIC_GAIN_9_5DB;
    } else if (db < 15) {
        gain_db = ES8389_MIC_GAIN_12_5DB;
    } else if (db < 18) {
        gain_db = ES8389_MIC_GAIN_15_5DB;
    } else if (db < 21) {
        gain_db = ES8389_MIC_GAIN_18_5DB;
    } else if (db < 24) {
        gain_db = ES8389_MIC_GAIN_21_5DB;
    } else if (db < 27) {
        gain_db = ES8389_MIC_GAIN_24_5DB;
    } else if (db < 30) {
        gain_db = ES8389_MIC_GAIN_27_5DB;
    } else if (db < 33) {
        gain_db = ES8389_MIC_GAIN_30_5DB;
    } else if (db < 36) {
        gain_db = ES8389_MIC_GAIN_33_5DB;
    } else {
        gain_db = ES8389_MIC_GAIN_36_5DB;
    }
    return gain_db;
}

static int es8389_apply_mic_pga_gain(audio_codec_es8389_t *codec, uint16_t channel_mask, float db)
{
    if (codec == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open == false) {
        ESP_LOGW(TAG, "mic PGA: codec not open");
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    es8389_mic_gain_t gain_db = es8389_float_db_to_mic_gain_enum(db);
    int ret = 0;
    if (channel_mask & ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0)) {
        uint8_t regv = es8389_pga_gain_byte(gain_db, ES8389_ADCL_InputSel, 0);
        ESP_LOGD(TAG, "Mic L PGA: mask=0x%x db=%d enum=%d reg=0x%02x", (unsigned)channel_mask, (int)db, (int)gain_db, (unsigned)regv);
        ret |= es8389_write_reg(codec, ES8389_PGA1_GAIN_CONTROL_REG0x72, regv);
    }
    if (channel_mask & ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1)) {
        uint8_t regv = es8389_pga_gain_byte(gain_db, ES8389_ADCR_InputSel, 0);
        ESP_LOGD(TAG, "Mic R PGA: mask=0x%x db=%d enum=%d reg=0x%02x", (unsigned)channel_mask, (int)db, (int)gain_db, (unsigned)regv);
        ret |= es8389_write_reg(codec, ES8389_PGA1_GAIN_CONTROL_REG0x73, regv);
    }
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int __attribute__((unused)) es8389_set_bias_standby(audio_codec_es8389_t *codec)
{
    int ret = ESP_CODEC_DEV_OK;
    ret |= es8389_update_bits(codec, ES8389_DAC_CONTROL_REG0x40, 0x03, 0x03);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x10, 0xD4);
    vTaskDelay(pdMS_TO_TICKS(70));
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x61, 0x59);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x64, 0x00);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x03, 0x00);
    ret |= es8389_write_reg(codec, ES8389_RESET_REG0x00, 0x7E);
    ret |= es8389_update_bits(codec, ES8389_DAC_CONTROL_REG0x40, 0x03, 0x00);

    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

/**
 * @brief  Bring ES8389 analog bias from standby to active.
 *
 *         The chip may enter analog standby when I2S clocks (BCLK/LRCK, or MCLK if used)
 *         are absent. After I2S is re-enabled, call this again to restore analog power
 *         and ADC/DAC bias (for example from es8389_set_fs on stream reconfiguration).
 */
static int es8389_set_bias_on(audio_codec_es8389_t *codec)
{
    int ret = ESP_CODEC_DEV_OK;
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x4D, 0x00);
    ret |= es8389_update_bits(codec, ES8389_ANALOG_CONTROL_REG0x69, 0x20, 0x20);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x61, 0xD9);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x64, 0x8F);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x10, 0xE4);
    ret |= es8389_write_reg(codec, ES8389_RESET_REG0x00, 0x01);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x03, 0xC3);
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x24, 0x6A);
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x25, (uint8_t)(0x0A + (0 << 6) + (0 << 5)));

    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_config_fmt(audio_codec_es8389_t *codec, es_i2s_fmt_t fmt)
{
    int ret = ESP_CODEC_DEV_OK;
    int state = 0;

    switch (fmt) {
        case ES_I2S_NORMAL:
            ESP_LOGD(TAG, "es8389 in I2S Format");
            state |= ES8389_DAIFMT_I2S;
            ret |= es8389_update_bits(codec, ES8389_CLK_MANAGER_REG0x0C, 0xE0, 0x00);
            break;
        case ES_I2S_LEFT:
        case ES_I2S_RIGHT:
            ESP_LOGD(TAG, "es8389 in LJ Format");
            state |= ES8389_DAIFMT_LEFT_J;
            ret |= es8389_update_bits(codec, ES8389_CLK_MANAGER_REG0x0C, 0xE0, 0x40);
            break;
        case ES_I2S_DSP:
            ESP_LOGD(TAG, "es8389 in DSP-A Format");
            state |= ES8389_DAIFMT_DSP_A;
            ret |= es8389_update_bits(codec, ES8389_CLK_MANAGER_REG0x0C, 0xE0, 0x80);
            break;
        default:
            ESP_LOGD(TAG, "es8389 in DSP-B Format");
            state |= ES8389_DAIFMT_DSP_B;
            ret |= es8389_update_bits(codec, ES8389_CLK_MANAGER_REG0x0C, 0xE0, 0xA0);
            break;
    }

    ret |= es8389_update_bits(codec, ES8389_ADC_SP_CONTROL_REG0x20, ES8389_MASK_DAIFMT, state);
    ret |= es8389_update_bits(codec, ES8389_DAC_CONTROL_REG0x40, ES8389_MASK_DAIFMT, state);

    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_set_bits_per_sample(audio_codec_es8389_t *codec, int bits)
{
    int ret = ESP_CODEC_DEV_OK;
    int state = 0;

    switch (bits) {
        case 16:
        default:
            state |= ES8389_S16_LE;
            break;
        case 18:
            state |= ES8389_S18_LE;
            break;
        case 20:
            state |= ES8389_S20_LE;
            break;
        case 24:
            state |= ES8389_S24_LE;
            break;
        case 32:
            state |= ES8389_S32_LE;
            break;
    }

    ret |= es8389_update_bits(codec, ES8389_ADC_SP_CONTROL_REG0x20, ES8389_MASK_DATALEN, state);
    ret |= es8389_update_bits(codec, ES8389_DAC_CONTROL_REG0x40, ES8389_MASK_DATALEN, state);

    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int get_coeff(uint32_t mclk, uint32_t rate)
{
    for (int i = 0; i < (int)(sizeof(coeff_div) / sizeof(coeff_div[0])); i++) {
        if (coeff_div[i].Ratio == rate && coeff_div[i].MCLK == mclk) {
            return i;
        }
    }

    return -1;
}

static int es8389_suspend(audio_codec_es8389_t *codec)
{
    int ret = ESP_CODEC_DEV_OK;
    ret |= es8389_update_bits(codec, ES8389_DAC_CONTROL_REG0x40, 0x03, 0x03);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x10, 0xD4);
    vTaskDelay(pdMS_TO_TICKS(70));
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x61, 0x59);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x64, 0x00);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x03, 0x00);
    ret |= es8389_write_reg(codec, ES8389_RESET_REG0x00, 0x7E);
    ret |= es8389_update_bits(codec, ES8389_DAC_CONTROL_REG0x40, 0x03, 0x00);

    ret |= es8389_write_reg(codec, ES8389_MISC_CONTROL_REG0x01, 0x28);
    ret |= es8389_update_bits(codec, ES8389_ANALOG_CONTROL_REG0x69, 0x20, 0x00);
    ret |= es8389_write_reg(codec, ES8389_VMID_CONTROL_REG0x60, 0x00);
    ret |= es8389_write_reg(codec, ES8389_RESET_REG0x00, 0x00);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x10, 0xCC);
    vTaskDelay(pdMS_TO_TICKS(500));
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x10, 0x00);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x61, 0x08);
    ret |= es8389_write_reg(codec, ES8389_ISOLATION_CONTROL_REG0xF3, 0xC1);
    ret |= es8389_write_reg(codec, ES8389_PULL_DOWN_CONTROL_REG0xF2, 0x00);

    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static uint8_t es8389_lr_mute_mask_from_ch_mask(int ch_mask)
{
    if (ch_mask == 0) {
        return 0x03;
    }
    uint8_t mute_bits = 0;
    if (ch_mask & ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0)) {
        mute_bits |= 0x01;
    }
    if (ch_mask & ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1)) {
        mute_bits |= 0x02;
    }
    return mute_bits ? mute_bits : 0x03;
}

static int es8389_adc_mute(const audio_codec_if_t *h, int ch_mask, bool mute)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open == false) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    uint8_t mute_bits = es8389_lr_mute_mask_from_ch_mask(ch_mask);
    int regv = 0;
    int ret = ESP_CODEC_DEV_OK;
    ret |= es8389_read_reg(codec, ES8389_ADC_SP_CONTROL_REG0x20, &regv);
    if (ret != ESP_CODEC_DEV_OK) {
        return ESP_CODEC_DEV_READ_FAIL;
    }
    regv &= (int)(0xFFu ^ mute_bits);
    if (mute) {
        regv |= mute_bits;
    }
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x20, regv);
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_dac_mute(const audio_codec_if_t *h, int ch_mask, bool mute)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open == false) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    uint8_t mute_bits = es8389_lr_mute_mask_from_ch_mask(ch_mask);
    int regv = 0;
    int ret = ESP_CODEC_DEV_OK;
    ret |= es8389_read_reg(codec, ES8389_DAC_CONTROL_REG0x40, &regv);
    if (ret != ESP_CODEC_DEV_OK) {
        return ESP_CODEC_DEV_READ_FAIL;
    }
    regv &= (int)(0xFFu ^ mute_bits);
    if (mute) {
        regv |= mute_bits;
    }
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x40, regv);
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_dac_set_vol(const audio_codec_if_t *h, int ch_mask, float db_value)
{
    int ret = ESP_CODEC_DEV_OK;
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;

    if (codec == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open == false) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }

    db_value -= codec->hw_gain;
    int reg = esp_codec_dev_vol_calc_reg(&vol_range, db_value);
    ESP_LOGD(TAG, "Set volume reg:%x db:%d", (unsigned)reg, (int)db_value);
    if (ch_mask == 0 || (ch_mask & ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0))) {
        ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x46, (uint8_t)reg);
    }
    if (ch_mask == 0 || (ch_mask & ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1))) {
        ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x47, (uint8_t)reg);
    }
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_adc_set_vol(const audio_codec_if_t *h, int ch_mask, float db)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open == false) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    uint16_t mask = (uint16_t)ch_mask;
    if (mask == 0) {
        mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0) | ESP_CODEC_DEV_MAKE_CHANNEL_MASK(1);
    }
    return es8389_apply_mic_pga_gain(codec, mask, db);
}

static int es8389_adc_start(audio_codec_es8389_t *codec)
{
    return es8389_set_bias_on(codec);
    int ret = ESP_CODEC_DEV_OK;
    ret |= es8389_write_reg(codec, 0x00, 0x01);
    // ret |= es8389_write_reg(codec, 0x61, 0xDF, 0xD9); // This will config dac, do not call this
    ret |= es8389_write_reg(codec, 0x64, 0x8F);
    ret |= es8389_write_reg(codec, 0x6D, 0x16);
    ret |= es8389_write_reg(codec, 0x6E, 0xAA);
    ret |= es8389_write_reg(codec, 0x6F, 0x66);
    ret |= es8389_write_reg(codec, 0x70, 0x99);
    ret |= es8389_write_reg(codec, 0x72, 0x10);
    ret |= es8389_write_reg(codec, 0x73, 0x10);
    // ret |= es8389_write_reg(codec, 0x20, 0x00); // This will config bits and fmt, so don't call this
    // ret |= es8389_update_bits(codec, 0x10, 0x20, 0x20); // This will config dac, do not call this
    ret |= es8389_write_reg(codec, 0x03, 0xC3);
    // ret |= es8389_write_reg(codec, 0x10, 0xD4); // This config dac, do not call this
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_adc_stop(audio_codec_es8389_t *codec)
{
    int ret = ESP_CODEC_DEV_OK;
    // ret |= es8389_write_reg(codec, 0x20, 0x03); // This will config bits and fmt, so don't call this
    ret |= es8389_write_reg(codec, 0x64, 0x00);
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_dac_start(audio_codec_es8389_t *codec)
{
    return es8389_set_bias_on(codec);
    int ret = ESP_CODEC_DEV_OK;
    ret |= es8389_write_reg(codec, 0x4D, 0x02);
    ret |= es8389_write_reg(codec, 0x69, 0x20);
    ret |= es8389_update_bits(codec, 0x61, 0x20, 0x20);
    ret |= es8389_write_reg(codec, 0x10, 0xE4);
    ret |= es8389_write_reg(codec, 0x00, 0x01);
    ret |= es8389_write_reg(codec, 0x03, 0xC3);
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_dac_stop(audio_codec_es8389_t *codec)
{
    int ret = 0;
    ret |= es8389_update_bits(codec, 0x61, 0x20, 0x00);
    ret |= es8389_write_reg(codec, 0x10, 0xD4);
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static void es8389_pa_power(audio_codec_es8389_t *codec, es_pa_setting_t pa_setting)
{
    int16_t pa_pin = codec->cfg.pa_cfg.pa_pin;
    const audio_codec_gpio_if_t *gpio_if = codec->cfg.gpio_if;
    if (pa_pin == -1 || gpio_if == NULL) {
        ESP_LOGD(TAG, "Skip PA control: pa_pin:%d, gpio_if:%p", pa_pin, gpio_if);
        return;
    }
    bool pa_active_low = codec->cfg.pa_cfg.pa_active_low;
    if (pa_setting & ES_PA_SETUP) {
        gpio_if->setup(pa_pin, AUDIO_GPIO_DIR_OUT, AUDIO_GPIO_MODE_FLOAT);
    }
    if (pa_setting & ES_PA_ENABLE) {
        gpio_if->set(pa_pin, pa_active_low ? false : true);
    }
    if (pa_setting & ES_PA_DISABLE) {
        gpio_if->set(pa_pin, pa_active_low ? true : false);
    }
}

static int es8389_pa_enable(const audio_codec_if_t *h, bool enable)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open == false) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    es8389_pa_power(codec, enable ? ES_PA_ENABLE : ES_PA_DISABLE);
    return ESP_CODEC_DEV_OK;
}

static int es8389_adc_enable(const audio_codec_if_t *h, bool enable)
{
    int ret = ESP_CODEC_DEV_OK;
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open == false) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    if (enable == codec->adc_enabled) {
        return ESP_CODEC_DEV_OK;
    }
    if (enable == false) {
        ret |= es8389_adc_mute(h, 0, true);
        ret |= es8389_adc_stop(codec);
    } else {
        ret |= es8389_adc_start(codec);
        ret |= es8389_adc_mute(h, 0, false);
    }
    if (ret == ESP_CODEC_DEV_OK) {
        codec->adc_enabled = enable;
        ESP_LOGD(TAG, "Codec adc is %s", enable ? "enabled" : "disabled");
    }
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_dac_enable(const audio_codec_if_t *h, bool enable)
{
    int ret = ESP_CODEC_DEV_OK;
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open == false) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    if (enable == codec->dac_enabled) {
        return ESP_CODEC_DEV_OK;
    }
    if (enable == false) {
        ret |= es8389_dac_mute(h, 0x03, true);
        es8389_pa_power(codec, ES_PA_DISABLE);
        codec->dac_enabled = false;
        ret |= es8389_dac_stop(codec);
    } else {
        ret |= es8389_dac_start(codec);
        es8389_pa_power(codec, ES_PA_ENABLE);
        ret |= es8389_dac_mute(h, 0x03, false);
        if (ret != ESP_CODEC_DEV_OK) {
            es8389_pa_power(codec, ES_PA_DISABLE);
            (void)es8389_dac_stop(codec);
        }
    }
    if (ret == ESP_CODEC_DEV_OK) {
        codec->dac_enabled = enable;
        ESP_LOGD(TAG, "Codec dac is %s", enable ? "enabled" : "disabled");
    }
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_config_sample(audio_codec_es8389_t *codec, int sample_rate, uint32_t sysclk_hz)
{
    int ret = ESP_CODEC_DEV_OK;

    int ratio = (int)(sysclk_hz / (uint32_t)sample_rate);
    int coeff = get_coeff(sysclk_hz, (uint32_t)ratio);

    ESP_LOGD(TAG, "sysclk_hz: %lu, ratio: %d, sample_rate: %d, coeff: %d",
             (unsigned long)sysclk_hz, ratio, sample_rate, coeff);

    if (coeff < 0) {
        ESP_LOGE(TAG, "Unable to configure sample rate %dHz with %luHz system clock",
                 sample_rate, (unsigned long)sysclk_hz);
        return ESP_CODEC_DEV_NOT_SUPPORT;
    } else {
        ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x04, coeff_div[coeff].Reg0x04);
        ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x05, coeff_div[coeff].Reg0x05);
        ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x06, coeff_div[coeff].Reg0x06);
        ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x07, coeff_div[coeff].Reg0x07);
        ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x08, coeff_div[coeff].Reg0x08);
        ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x09, coeff_div[coeff].Reg0x09);
        ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x0A, coeff_div[coeff].Reg0x0A);
        ret |= es8389_update_bits(codec, ES8389_CLK_MANAGER_REG0x0F, 0xC0, coeff_div[coeff].Reg0x0F);
        ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x11, coeff_div[coeff].Reg0x11);
        ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x21, coeff_div[coeff].Reg0x21);
        ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x22, coeff_div[coeff].Reg0x22);
        ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x26, coeff_div[coeff].Reg0x26);
        ret |= es8389_update_bits(codec, 0x30, 0xC0, coeff_div[coeff].Reg0x30);
        ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x41, coeff_div[coeff].Reg0x41);
        ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x42, coeff_div[coeff].Reg0x42);
        ret |= es8389_update_bits(codec, ES8389_DAC_CONTROL_REG0x43, 0x81, coeff_div[coeff].Reg0x43);
        ret |= es8389_update_bits(codec, ES8389_CHIP_MISC_CONTROL_REG0xF0, 0x73, coeff_div[coeff].Reg0xF0);
        ret |= es8389_write_reg(codec, ES8389_CSM_STATE_REG0xF1, coeff_div[coeff].Reg0xF1);
        ret |= es8389_write_reg(codec, 0x16, coeff_div[coeff].Reg0x16);
        ret |= es8389_write_reg(codec, 0x18, coeff_div[coeff].Reg0x18);
        ret |= es8389_write_reg(codec, 0x19, coeff_div[coeff].Reg0x19);
    }

    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static inline void es8389_apply_cfg(audio_codec_es8389_t *codec, const es8389_codec_cfg_t *codec_cfg)
{
    memcpy(&codec->cfg, codec_cfg, sizeof(es8389_codec_cfg_t));
    if (codec->cfg.sys_cfg.is_master) {
        codec->cfg.sys_cfg.no_mclk = false;
    }
    codec->use_mclk = !codec->cfg.sys_cfg.no_mclk;
    codec->dac_ref_enabled = codec->cfg.dac_cfg.ref_enable;
}

static int es8389_open(const audio_hw_base_t *h, void *cfg, int cfg_size)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    es8389_codec_cfg_t *codec_cfg = (es8389_codec_cfg_t *)cfg;
    if (codec == NULL || codec_cfg == NULL || codec_cfg->ctrl_if == NULL || cfg_size != sizeof(es8389_codec_cfg_t)) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    int ret = ESP_CODEC_DEV_OK;

    ret |= es8389_write_reg(codec, ES8389_ISOLATION_CONTROL_REG0xF3, 0x00);
    ret |= es8389_write_reg(codec, ES8389_RESET_REG0x00, 0x7E);
    ret |= es8389_write_reg(codec, ES8389_ISOLATION_CONTROL_REG0xF3, 0x38);
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x24, 0x64);
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x25, (int)(0x04 + (0 << 6) + (0 << 5)));
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x45, (int)(0x03 + (0 << 6) + (0 << 5)));
    ret |= es8389_write_reg(codec, ES8389_VMID_CONTROL_REG0x60, 0x2A);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x61, 0xC9);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x62, 0x4F);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x63, 0x06);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x6B, 0x00);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x6D, (int)(0x16 + (0 & 0xC0)));
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x6E, 0xAA);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x6F, 0x66);
    ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x70, 0x99);

    if (ES8389_Analog_DriveSel == ES8389_DriveSel_LowPower) {
        ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x6B, 0x80);
        ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x6C, 0x0F);
        ret |= es8389_write_reg(codec, ES8389_ANALOG_CONTROL_REG0x70, 0x66);
    }

    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x23, (int)(0x00 + (0 & 0xC0) + (0 << 2) + (0 & 0x03)));
    ret |= es8389_write_reg(codec, ES8389_PGA1_GAIN_CONTROL_REG0x72, (int)((ES8389_ADCL_InputSel << 4) + 0));
    ret |= es8389_write_reg(codec, ES8389_PGA1_GAIN_CONTROL_REG0x73, (int)((ES8389_ADCR_InputSel << 4) + 0));
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x10, 0xC4);
    ret |= es8389_write_reg(codec, ES8389_MISC_CONTROL_REG0x01, (int)(0x08 + (0 << 7) + (0 << 6) + (0 << 5) + (0 << 0)));
    ret |= es8389_write_reg(codec, ES8389_CSM_STATE_REG0xF1, 0x00);
    ret |= es8389_write_reg(codec, 0x12, 0x01);
    ret |= es8389_write_reg(codec, 0x13, 0x01);
    ret |= es8389_write_reg(codec, 0x14, 0x01);
    ret |= es8389_write_reg(codec, 0x15, 0x01);
    ret |= es8389_write_reg(codec, 0x16, 0x35);
    ret |= es8389_write_reg(codec, 0x17, 0x09);
    ret |= es8389_write_reg(codec, 0x18, 0x91);
    ret |= es8389_write_reg(codec, 0x19, 0x28);
    ret |= es8389_write_reg(codec, 0x1A, 0x01);
    ret |= es8389_write_reg(codec, 0x1B, 0x01);
    ret |= es8389_write_reg(codec, 0x1C, 0x11);
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x2A, (int)(0x00 + (0 << 4)));
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x20, (int)(0x00 + ES8389_S16_LE + (0 << 4) + ES8389_DAIFMT_I2S + (0 << 1) + (0 << 0)));
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x40, (int)(0x00 + ES8389_S16_LE + (0 << 4) + ES8389_DAIFMT_I2S + (0 << 1) + (0 << 0)));
    ret |= es8389_write_reg(codec, ES8389_CHIP_MISC_CONTROL_REG0xF0, (int)(0x1 + (0 << 3) + (0 << 2)));
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x02, (int)(0x00 + (0 << 6) + (0 << 1) + (0 << 0)));
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x04, 0x00);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x05, 0x10);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x06, 0x00);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x07, 0xC0);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x08, 0x00);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x09, 0xC0);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x0A, 0x80);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x0B, 4);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x0C, (int)(256 >> 8));
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x0D, (int)(256 & 0xFF));
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x0F, 0x10);
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x21, 0x1F);
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x22, 0x7F);
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x2F, 0xC0);
    ret |= es8389_write_reg(codec, 0x30, 0xF4);
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x31, (int)(0x00 + (0 << 7) + (0 << 6)));
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x44, (int)(0x00 + (0 << 3) + (0 << 2) + (0 << 1) + (0 << 0)));
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x41, 0x7F);
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x42, 0x7F);
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x43, 0x10);
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x49, (int)(0x0F + (0 << 4)));
    ret |= es8389_write_reg(codec, 0x4C, 0xC0);

    ret |= es8389_write_reg(codec, ES8389_RESET_REG0x00, 0x00);
    ret |= es8389_write_reg(codec, ES8389_CLK_MANAGER_REG0x03, 0xC1);
    ret |= es8389_write_reg(codec, ES8389_RESET_REG0x00, 0x01);
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x4D, 0x00);

    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x26, 191);
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x27, 191);
    ret |= es8389_write_reg(codec, ES8389_ADC_SP_CONTROL_REG0x28, 191);
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x46, 191);
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x47, 191);
    ret |= es8389_write_reg(codec, ES8389_DAC_CONTROL_REG0x48, (int)(95 << 1));

    ret |= es8389_set_bias_on(codec);

    if (codec_cfg->sys_cfg.is_master) {
        ret |= es8389_update_bits(codec, ES8389_MISC_CONTROL_REG0x01, ES8389_MASK_MSModeSel, 1);
    } else {
        ret |= es8389_update_bits(codec, ES8389_MISC_CONTROL_REG0x01, ES8389_MASK_MSModeSel, 0);
    }
    ESP_LOGI(TAG, "Work in %s mode", codec_cfg->sys_cfg.is_master ? "Master" : "Slave");

    // Select clock source for internal mclk
    bool use_mclk = !codec->cfg.sys_cfg.no_mclk;
    if (use_mclk) {
        ret |= es8389_update_bits(codec, ES8389_CLK_MANAGER_REG0x02, 0xC0, 0 << 6);
        codec->use_mclk = true;
    } else {
        ret |= es8389_update_bits(codec, ES8389_CLK_MANAGER_REG0x02, 0xC0, 1 << 6);
        codec->use_mclk = false;
    }
    ESP_LOGI(TAG, "Clock source: %s", use_mclk ? "MCLK PIN" : "BCLK PIN");

    // Set ADC and DAC data format
    if (codec->dac_ref_enabled) {
        /* Enable internal reference signal (ADCL + ADCR + DACL + DACR) */
        ret |= es8389_update_bits(codec, ES8389_ADC_SP_CONTROL_REG0x23, 0x80, 0x80);
        ret |= es8389_write_reg(codec, ES8389_CHIP_MISC_CONTROL_REG0xF0, (int)(0x12 + (1 << 3) + (0 << 2)));
    } else {
        ret |= es8389_write_reg(codec, ES8389_CHIP_MISC_CONTROL_REG0xF0, (int)(0x12 + (0 << 3) + (0 << 2)));
    }
    ESP_LOGI(TAG, "Reference signal: %s", codec->dac_ref_enabled ? "Enabled" : "Disabled");

    if (ret != 0) {
        return ESP_CODEC_DEV_WRITE_FAIL;
    }
    codec->adc_enabled = false;
    codec->dac_enabled = false;
    codec->is_open = true;
    return ESP_CODEC_DEV_OK;
}

static int es8389_close(const audio_hw_base_t *h)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    int ret = ESP_CODEC_DEV_OK;
    if (codec == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open) {
        audio_codec_ctrl_info_t ctrl_info = {0};
        codec->cfg.ctrl_if->get_info(codec->cfg.ctrl_if, &ctrl_info);
        int ref_count = audio_codec_ctrl_ref_release(&ctrl_info);
        if (ref_count < 0) {
            return ESP_CODEC_DEV_WRITE_FAIL;
        }
        if (ref_count == 0) {
            ret |= es8389_adc_mute(&codec->base, 0x03, true);
            ret |= es8389_dac_mute(&codec->base, 0x03, true);
            es8389_pa_power(codec, ES_PA_DISABLE);
            ret |= es8389_suspend(codec);
            ESP_LOGI(TAG, "Codec hardware closed");
        } else {
            ESP_LOGI(TAG, "Codec still in use (ref_count=%d), skip hardware close", ref_count);
        }
        codec->adc_enabled = false;
        codec->dac_enabled = false;
        memset(&codec->clk_info, 0, sizeof(codec->clk_info));
        codec->is_open = false;
    }
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static bool es8389_is_open(const audio_hw_base_t *h)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL) {
        return false;
    }
    return codec->is_open;
}

static int es8389_set_sysclk(const audio_hw_base_t *h, const esp_codec_dev_sys_clk_info_t *clk_info)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL) {
        ESP_LOGE(TAG, "Set codec clock failed: handle is NULL");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (clk_info == NULL) {
        memset(&codec->clk_info, 0, sizeof(codec->clk_info));
        return ESP_CODEC_DEV_OK;
    }
    if (codec->is_open == false) {
        ESP_LOGE(TAG, "Set codec clock failed: codec is not open");
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    if (clk_info->sample_rate == 0 || clk_info->total_slot == 0 || clk_info->bclk_hz == 0) {
        ESP_LOGE(TAG, "Set codec clock failed: invalid clock geometry");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    codec->clk_info = *clk_info;
    return ESP_CODEC_DEV_OK;
}

static int es8389_set_fs(const audio_hw_base_t *h, esp_codec_dev_sample_info_t *fs, esp_codec_dev_type_t type)
{
    (void)type;
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    int ret = ESP_CODEC_DEV_OK;
    if (codec == NULL || fs == NULL || fs->sample_rate == 0) {
        ESP_LOGE(TAG, "Set codec format failed: invalid argument");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open == false) {
        ESP_LOGE(TAG, "Set codec format failed: codec is not open");
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    if (codec->clk_info.sample_rate != 0 && codec->clk_info.sample_rate != fs->sample_rate) {
        ESP_LOGE(TAG, "Set codec clock failed: Bus sample rate %lu does not match requested rate %lu",
                 (unsigned long)codec->clk_info.sample_rate, (unsigned long)fs->sample_rate);
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    uint32_t sysclk_hz;
    if (codec->use_mclk) {
        uint16_t mclk_multiple = fs->mclk_multiple ? fs->mclk_multiple : MCLK_DEFAULT_DIV;
        sysclk_hz = codec->clk_info.mclk_hz ? codec->clk_info.mclk_hz
                                            : (uint32_t)fs->sample_rate * mclk_multiple;
    } else {
        uint32_t fallback_hz = (uint32_t)fs->sample_rate * fs->bits_per_sample * ES8389_NO_MCLK_LEGACY_FRAME_MUL;
        sysclk_hz = codec->clk_info.sample_rate != 0 ? codec->clk_info.bclk_hz : fallback_hz;
    }
    ret = es8389_config_sample(codec, fs->sample_rate, sysclk_hz);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }

    ret |= es8389_set_bits_per_sample(codec, fs->bits_per_sample);
    ret |= es8389_config_fmt(codec, ES_I2S_NORMAL);
    /* I2S re-enable after clock gap: codec may have entered standby; restore bias. */
    ret |= es8389_set_bias_on(codec);
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_get_i2s_req(const audio_hw_base_t *h, const esp_codec_dev_sample_info_t *fs,
                              esp_codec_dev_type_t dev_type, esp_codec_dev_i2s_req_t *req)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL || fs == NULL || req == NULL || (dev_type & ESP_CODEC_DEV_TYPE_IN_OUT) == 0) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    /* In BCLK-derived no_mclk mode, when the host uses a 40 MHz clock source (e.g. XTAL),
     * 32fs at 44.1 / 48 kHz suffers severe fractional-divider BCLK jitter. Require at least
     * 64fs to mitigate the host clock jitter rather than an ES8389 limitation itself. */
    req->min_frame_bits = (!codec->use_mclk && fs->sample_rate >= 44100) ? 64 : 0;
    return ESP_CODEC_DEV_OK;
}

static int es8389_set_reg(const audio_hw_base_t *h, int reg, int value)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open == false) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    int ret = es8389_write_reg(codec, reg, value);
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int es8389_get_reg(const audio_hw_base_t *h, int reg, int *value)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL || value == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->is_open == false) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    int ret = es8389_read_reg(codec, reg, value);
    return (ret == ESP_CODEC_DEV_OK) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_READ_FAIL;
}

static void es8389_dump(const audio_hw_base_t *h)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL || codec->is_open == false) {
        return;
    }
    codec_reg_dump_ctx_t dump;
    codec_reg_dump_init(&dump, TAG, 2);
    for (int i = 0; i < ES8389_MAX_REGISTER; i++) {
        int value = 0;
        int ret = es8389_read_reg(codec, i, &value);
        if (ret != ESP_CODEC_DEV_OK) {
            break;
        }
        codec_reg_dump_push(&dump, i, value);
    }
    codec_reg_dump_end(&dump);
}

static int es8389_get_adc_label(const audio_hw_base_t *h, const char **label)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL || label == NULL || codec->adc_label[0] == '\0') {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    *label = codec->adc_label;
    return ESP_CODEC_DEV_OK;
}

static int es8389_set_adc_label(const audio_hw_base_t *h, const char *label)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL || label == NULL || label[0] == '\0') {
        ESP_LOGE(TAG, "Set ADC label failed: invalid argument");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (codec->adc_enabled) {
        ESP_LOGE(TAG, "Set ADC label failed: ADC is enabled");
        return ESP_CODEC_DEV_WRONG_STATE;
    }

    size_t label_len = strlen(label);
    if (label_len >= sizeof(codec->adc_label)) {
        ESP_LOGE(TAG, "Set ADC label failed: label is too long");
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    uint16_t active_mask = 0;
    uint8_t channel_num = 0;
    int ret = audio_codec_adc_label_parse(label, &active_mask, &channel_num);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    if (channel_num == 0 || channel_num > 4 || active_mask == 0) {
        ESP_LOGE(TAG, "Set ADC label failed: invalid channel configuration");
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    memcpy(codec->adc_label, label, label_len + 1);
    codec->cfg.adc_cfg.label = codec->adc_label;
    return ESP_CODEC_DEV_OK;
}

static int es8389_get_order_list(const audio_hw_base_t *h, const esp_codec_dev_device_map_info_t **order_list, int *list_size)
{
    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)h;
    if (codec == NULL || order_list == NULL || list_size == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    *list_size = sizeof(order_info) / sizeof(order_info[0]);
    *order_list = order_info;
    return ESP_CODEC_DEV_OK;
}

static int es8389_copy_caps(const esp_codec_dev_capability_t *src_caps, int src_count,
                            esp_codec_dev_capability_t *out_caps, int *out_count)
{
    if (out_caps == NULL || *out_count == 0) {
        *out_count = src_count;
        return ESP_CODEC_DEV_OK;
    }
    if (*out_count < src_count) {
        *out_count = src_count;
        ESP_LOGE(TAG, "Copy capabilities failed: output capacity is smaller than %d", src_count);
        return ESP_CODEC_DEV_NO_MEM;
    }
    for (int i = 0; i < src_count; i++) {
        out_caps[i] = src_caps[i];
    }
    *out_count = src_count;
    return ESP_CODEC_DEV_OK;
}

static int es8389_get_caps(const audio_hw_base_t *h, esp_codec_dev_type_t dev_type,
                           esp_codec_dev_capability_t *caps, int *count)
{
    if (h == NULL || count == NULL || *count < 0 ||
        dev_type == ESP_CODEC_DEV_TYPE_NONE || (dev_type & ~(ESP_CODEC_DEV_TYPE_IN_OUT)) != 0) {
        ESP_LOGE(TAG, "Get capabilities failed: invalid argument");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    const esp_codec_dev_capability_t adc_caps = {
        .name = TAG,
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .mode = ESP_CODEC_DEV_CAPS_MODE_FLEXIBLE,
        .flexible = {
            .max_channels = 4,  // Two ADCs plus two DAC reference channels
            .bits_per_sample = es8389_cap_bits,
            .bits_num = sizeof(es8389_cap_bits) / sizeof(es8389_cap_bits[0]),
            .sample_rates = es8389_cap_rates,
            .sample_rate_num = sizeof(es8389_cap_rates) / sizeof(es8389_cap_rates[0]),
        },
    };
    const esp_codec_dev_capability_t dac_caps = {
        .name = TAG,
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .mode = ESP_CODEC_DEV_CAPS_MODE_FLEXIBLE,
        .flexible = {
            .max_channels = 2,
            .bits_per_sample = es8389_cap_bits,
            .bits_num = sizeof(es8389_cap_bits) / sizeof(es8389_cap_bits[0]),
            .sample_rates = es8389_cap_rates,
            .sample_rate_num = sizeof(es8389_cap_rates) / sizeof(es8389_cap_rates[0]),
        },
    };
    if (dev_type == ESP_CODEC_DEV_TYPE_IN) {
        return es8389_copy_caps(&adc_caps, 1, caps, count);
    }
    if (dev_type == ESP_CODEC_DEV_TYPE_OUT) {
        return es8389_copy_caps(&dac_caps, 1, caps, count);
    }
    const esp_codec_dev_capability_t in_out_caps[] = {adc_caps, dac_caps};
    return es8389_copy_caps(in_out_caps, 2, caps, count);
}

static void es8389_save_adc_label(audio_codec_es8389_t *codec, const char *label)
{
    codec->adc_label[0] = '\0';
    if (label != NULL) {
        strncpy(codec->adc_label, label, sizeof(codec->adc_label) - 1);
        codec->adc_label[sizeof(codec->adc_label) - 1] = '\0';
    }
}

const audio_codec_if_t *es8389_codec_new(es8389_codec_cfg_t *codec_cfg)
{
    if (codec_cfg == NULL || codec_cfg->ctrl_if == NULL) {
        ESP_LOGE(TAG, "Wrong codec config");
        return NULL;
    }
    if (codec_cfg->ctrl_if->is_open(codec_cfg->ctrl_if) == false) {
        ESP_LOGE(TAG, "Control interface not open yet");
        return NULL;
    }
    if (codec_cfg->ctrl_if->read_reg == NULL || codec_cfg->ctrl_if->write_reg == NULL) {
        ESP_LOGE(TAG, "Control interface missing read/write callback");
        return NULL;
    }
    if (codec_cfg->ctrl_if->get_info == NULL) {
        ESP_LOGE(TAG, "Control interface missing get_info");
        return NULL;
    }
    audio_codec_ctrl_info_t ctrl_info = {0};
    if (codec_cfg->ctrl_if->get_info(codec_cfg->ctrl_if, &ctrl_info) != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Failed to get control interface info");
        return NULL;
    }

    audio_codec_es8389_t *codec = (audio_codec_es8389_t *)calloc(1, sizeof(audio_codec_es8389_t));
    if (codec == NULL) {
        ESP_LOGE(TAG, "Fail to alloc memory at %s:%d", __FUNCTION__, __LINE__);
        return NULL;
    }

    codec->base.hw_base.open = es8389_open;
    codec->base.hw_base.is_open = es8389_is_open;
    codec->base.hw_base.set_fs = es8389_set_fs;
    codec->base.hw_base.set_sysclk = es8389_set_sysclk;
    codec->base.hw_base.get_i2s_req = es8389_get_i2s_req;
    codec->base.hw_base.set_reg = es8389_set_reg;
    codec->base.hw_base.get_reg = es8389_get_reg;
    codec->base.hw_base.dump_reg = es8389_dump;
    codec->base.hw_base.get_order_list = es8389_get_order_list;
    codec->base.hw_base.get_adc_label = es8389_get_adc_label;
    codec->base.hw_base.set_adc_label = es8389_set_adc_label;
    codec->base.hw_base.get_caps = es8389_get_caps;
    codec->base.hw_base.close = es8389_close;
    codec->base.ctrl_if = codec_cfg->ctrl_if;
    es8389_save_adc_label(codec, codec_cfg->adc_cfg.label);

    codec->adc_ops.ops.enable = es8389_adc_enable;
    codec->adc_ops.ops.mute = es8389_adc_mute;
    codec->adc_ops.ops.set_vol = es8389_adc_set_vol;
    codec->base.adc_if = &codec->adc_ops;

    codec->dac_ops.ops.enable = es8389_dac_enable;
    codec->dac_ops.ops.mute = es8389_dac_mute;
    codec->dac_ops.ops.set_vol = es8389_dac_set_vol;
    codec->dac_ops.pa.enable = es8389_pa_enable;
    codec->base.dac_if = &codec->dac_ops;

    codec->hw_gain = esp_codec_dev_vol_calc_hw_gain(&codec_cfg->pa_cfg.hw_gain);
    do {
        int ref_count = audio_codec_ctrl_ref_acquire(&ctrl_info);
        if (ref_count < 0) {
            ESP_LOGE(TAG, "Failed to acquire codec device open reference");
            break;
        }
        es8389_apply_cfg(codec, codec_cfg);
        es8389_pa_power(codec, ES_PA_SETUP | ES_PA_DISABLE);
        if (ref_count == 1) {
            int ret = codec->base.hw_base.open(&codec->base.hw_base, &codec->cfg, sizeof(es8389_codec_cfg_t));
            if (ret != 0) {
                ESP_LOGE(TAG, "Open fail, ret: %d", ret);
                audio_codec_ctrl_ref_release(&ctrl_info);
                break;
            }
        } else {
            codec->is_open = true;
            codec->adc_enabled = false;
            codec->dac_enabled = false;
            ESP_LOGI(TAG, "Codec already opened, reusing (ref_count=%d)", ref_count);
        }
        return &codec->base;
    } while (0);
    if (codec) {
        free(codec);
    }
    return NULL;
}
