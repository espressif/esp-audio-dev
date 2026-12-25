/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <string.h>

#include "driver/i2s_std.h"
#include "driver/spi_common.h"
#include "unity.h"

#include "audio_codec_ctrl_if.h"
#include "audio_codec_data_if.h"
#include "audio_codec_gpio_if.h"
#include "audio_codec_if.h"
#include "audio_hw_base.h"
#include "esp_audio_hw_vad.h"
#include "es7210_adc.h"
#include "es7243_adc.h"
#include "es7243e_adc.h"
#include "es8311_codec.h"
#include "es8389_codec.h"
#include "cjc8910_codec.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "my_codec.h"

#define TEST_CTRL_REG_COUNT              (256)
#define TEST_ES8389_CLK_REG05            (0x05)
#define TEST_ES8389_RATIO32_AT_8K_REG05  (0x57)
#define TEST_ES8389_RATIO64_AT_8K_REG05  (0x4D)

typedef struct {
    audio_codec_ctrl_if_t    base;
    bool                     is_open;
    audio_codec_ctrl_info_t  info;
    uint8_t                  reg[TEST_CTRL_REG_COUNT];
} test_codec_ctrl_t;

typedef struct {
    int                          call_count;
    esp_codec_dev_type_t         last_dev_type;
    uint8_t                      last_total_slot;
    esp_codec_dev_channel_map_t  mapping;
    int                          ret;
} test_bus_map_query_ctx_t;

typedef struct {
    audio_codec_data_if_t      base;
    esp_codec_dev_map_query_t  in_map_query;
    esp_codec_dev_map_query_t  out_map_query;
    esp_codec_dev_bus_info_t   in_bus;
    esp_codec_dev_bus_info_t   out_bus;
} test_bus_data_if_t;

static bool test_bus_is_direction(esp_codec_dev_type_t dev_type)
{
    return dev_type == ESP_CODEC_DEV_TYPE_IN || dev_type == ESP_CODEC_DEV_TYPE_OUT;
}

static int test_codec_ctrl_open(const audio_codec_ctrl_if_t *ctrl, void *cfg, int cfg_size)
{
    (void)cfg;
    (void)cfg_size;
    test_codec_ctrl_t *codec_ctrl = (test_codec_ctrl_t *)ctrl;
    if (codec_ctrl == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    codec_ctrl->is_open = true;
    return ESP_CODEC_DEV_OK;
}

static bool test_codec_ctrl_is_open(const audio_codec_ctrl_if_t *ctrl)
{
    test_codec_ctrl_t *codec_ctrl = (test_codec_ctrl_t *)ctrl;
    return codec_ctrl && codec_ctrl->is_open;
}

static int test_codec_ctrl_read_reg(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len, void *data, int data_len)
{
    (void)reg_len;
    test_codec_ctrl_t *codec_ctrl = (test_codec_ctrl_t *)ctrl;
    if (codec_ctrl == NULL || data == NULL || data_len != 1 || reg < 0 || reg >= TEST_CTRL_REG_COUNT) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    *(uint8_t *)data = codec_ctrl->reg[reg];
    return ESP_CODEC_DEV_OK;
}

static int test_codec_ctrl_write_reg(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len, void *data, int data_len)
{
    (void)reg_len;
    test_codec_ctrl_t *codec_ctrl = (test_codec_ctrl_t *)ctrl;
    if (codec_ctrl == NULL || data == NULL || data_len != 1 || reg < 0 || reg >= TEST_CTRL_REG_COUNT) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    codec_ctrl->reg[reg] = *(uint8_t *)data;
    return ESP_CODEC_DEV_OK;
}

static int test_codec_ctrl_get_info(const audio_codec_ctrl_if_t *ctrl, audio_codec_ctrl_info_t *info)
{
    test_codec_ctrl_t *codec_ctrl = (test_codec_ctrl_t *)ctrl;
    if (codec_ctrl == NULL || info == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    *info = codec_ctrl->info;
    return ESP_CODEC_DEV_OK;
}

static int test_codec_ctrl_close(const audio_codec_ctrl_if_t *ctrl)
{
    test_codec_ctrl_t *codec_ctrl = (test_codec_ctrl_t *)ctrl;
    if (codec_ctrl == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    codec_ctrl->is_open = false;
    return ESP_CODEC_DEV_OK;
}

static void test_codec_ctrl_init(test_codec_ctrl_t *ctrl, uint16_t addr)
{
    memset(ctrl, 0, sizeof(*ctrl));
    ctrl->info.type = AUDIO_CODEC_CTRL_I2C;
    ctrl->info.i2c.addr = addr;
    ctrl->base.open = test_codec_ctrl_open;
    ctrl->base.is_open = test_codec_ctrl_is_open;
    ctrl->base.read_reg = test_codec_ctrl_read_reg;
    ctrl->base.write_reg = test_codec_ctrl_write_reg;
    ctrl->base.get_info = test_codec_ctrl_get_info;
    ctrl->base.close = test_codec_ctrl_close;
    TEST_ESP_OK(ctrl->base.open(&ctrl->base, NULL, 0));
}

static void assert_bus_info_equals(const esp_codec_dev_bus_info_t *actual,
                                   const esp_codec_dev_bus_info_t *expected)
{
    TEST_ASSERT_NOT_NULL(actual);
    TEST_ASSERT_NOT_NULL(expected);
    TEST_ASSERT_EQUAL(expected->mode, actual->mode);
    TEST_ASSERT_EQUAL_UINT32(expected->sample_rate, actual->sample_rate);
    TEST_ASSERT_EQUAL(expected->mclk_multiple, actual->mclk_multiple);
    TEST_ASSERT_EQUAL_UINT8(expected->total_slot, actual->total_slot);
    TEST_ASSERT_EQUAL_UINT8(expected->slot_bit, actual->slot_bit);
    TEST_ASSERT_EQUAL_UINT8(expected->data_bit, actual->data_bit);
    TEST_ASSERT_EQUAL_HEX16(expected->slot_mask, actual->slot_mask);
    TEST_ASSERT_EQUAL_HEX16(expected->total_frame_bits, actual->total_frame_bits);
}

static int test_bus_map_query_resolve(void *ctx, esp_codec_dev_type_t dev_type,
                                      uint8_t total_slot, esp_codec_dev_channel_map_t *mapping)
{
    test_bus_map_query_ctx_t *query_ctx = (test_bus_map_query_ctx_t *)ctx;
    if (query_ctx == NULL || mapping == NULL || !test_bus_is_direction(dev_type) || total_slot == 0) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    query_ctx->call_count++;
    query_ctx->last_dev_type = dev_type;
    query_ctx->last_total_slot = total_slot;
    *mapping = query_ctx->mapping;
    return query_ctx->ret;
}

static esp_codec_dev_map_query_t *test_bus_select_map_query(test_bus_data_if_t *data_if,
                                                            esp_codec_dev_type_t dev_type)
{
    if (dev_type == ESP_CODEC_DEV_TYPE_IN) {
        return &data_if->in_map_query;
    }
    if (dev_type == ESP_CODEC_DEV_TYPE_OUT) {
        return &data_if->out_map_query;
    }
    return NULL;
}

static esp_codec_dev_bus_info_t *test_bus_select_bus_info(test_bus_data_if_t *data_if,
                                                          esp_codec_dev_type_t dev_type)
{
    if (dev_type == ESP_CODEC_DEV_TYPE_IN) {
        return &data_if->in_bus;
    }
    if (dev_type == ESP_CODEC_DEV_TYPE_OUT) {
        return &data_if->out_bus;
    }
    return NULL;
}

static int test_bus_data_set_map_query(const audio_codec_data_if_t *h, esp_codec_dev_type_t dev_type,
                                       const esp_codec_dev_map_query_t *query)
{
    test_bus_data_if_t *data_if = (test_bus_data_if_t *)h;
    esp_codec_dev_map_query_t *stored_query = data_if ? test_bus_select_map_query(data_if, dev_type) : NULL;
    if (stored_query == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (query) {
        *stored_query = *query;
    } else {
        memset(stored_query, 0, sizeof(*stored_query));
    }
    return ESP_CODEC_DEV_OK;
}

static int test_bus_data_get_bus_info(const audio_codec_data_if_t *h, esp_codec_dev_type_t dev_type,
                                      esp_codec_dev_bus_info_t *bus_info)
{
    test_bus_data_if_t *data_if = (test_bus_data_if_t *)h;
    esp_codec_dev_bus_info_t *stored_bus = data_if ? test_bus_select_bus_info(data_if, dev_type) : NULL;
    if (stored_bus == NULL || bus_info == NULL) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    *bus_info = *stored_bus;
    return ESP_CODEC_DEV_OK;
}

static void test_bus_init_data_if(test_bus_data_if_t *data_if)
{
    memset(data_if, 0, sizeof(*data_if));
    data_if->base.set_map_query = test_bus_data_set_map_query;
    data_if->base.get_bus_info = test_bus_data_get_bus_info;
    data_if->in_bus = (esp_codec_dev_bus_info_t) {
        .mode = ESP_CODEC_DEV_I2S_MODE_TDM_PHILIPS,
        .sample_rate = 16000,
        .mclk_multiple = 256,
        .total_slot = 6,
        .slot_bit = 16,
        .data_bit = 16,
        .slot_mask = 0x000B,
        .total_frame_bits = 96,
    };
    data_if->out_bus = (esp_codec_dev_bus_info_t) {
        .mode = ESP_CODEC_DEV_I2S_MODE_STD_PHILIPS,
        .sample_rate = 48000,
        .mclk_multiple = 256,
        .total_slot = 2,
        .slot_bit = 32,
        .data_bit = 24,
        .slot_mask = 0x0003,
        .total_frame_bits = 64,
    };
}

static void assert_codec_tdm_order_rows(const audio_codec_if_t *codec_if)
{
    static const esp_codec_dev_device_map_info_t expected[] = {
        {ESP_CODEC_DEV_I2S_MODE_TDM_PHILIPS, 2, {.value = ESP_CODEC_DEV_CHANNEL_MAP_2CH(1, 2)}},
        {ESP_CODEC_DEV_I2S_MODE_TDM_PHILIPS, 4, {.value = ESP_CODEC_DEV_CHANNEL_MAP_4CH(1, 3, 2, 4)}},
        {ESP_CODEC_DEV_I2S_MODE_TDM_PHILIPS, 6, {.value = ESP_CODEC_DEV_CHANNEL_MAP_6CH(1, 3, 5, 2, 4, 6)}},
        {ESP_CODEC_DEV_I2S_MODE_TDM_PHILIPS, 8, {.value = ESP_CODEC_DEV_CHANNEL_MAP_8CH(1, 3, 5, 7, 2, 4, 6, 8)}},
    };
    const esp_codec_dev_device_map_info_t *rows = NULL;
    int row_count = 0;
    TEST_ASSERT_NOT_NULL(codec_if->hw_base.get_order_list);
    TEST_ESP_OK(codec_if->hw_base.get_order_list(&codec_if->hw_base, &rows, &row_count));
    TEST_ASSERT_NOT_NULL(rows);
    int tdm_row_count = 0;
    for (int row_idx = 0; row_idx < row_count; row_idx++) {
        if (rows[row_idx].mode == ESP_CODEC_DEV_I2S_MODE_TDM_PHILIPS) {
            tdm_row_count++;
        }
    }
    TEST_ASSERT_EQUAL_INT(4, tdm_row_count);
    for (size_t expected_idx = 0; expected_idx < sizeof(expected) / sizeof(expected[0]); expected_idx++) {
        const esp_codec_dev_device_map_info_t *match = NULL;
        for (int row_idx = 0; row_idx < row_count; row_idx++) {
            if (rows[row_idx].mode == expected[expected_idx].mode &&
                rows[row_idx].channels == expected[expected_idx].channels) {
                match = &rows[row_idx];
                break;
            }
        }
        TEST_ASSERT_NOT_NULL(match);
        TEST_ASSERT_EQUAL_HEX32(expected[expected_idx].map.value, match->map.value);
    }
}

static void test_es7210_order_table_has_expected_tdm_rows(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES7210_CODEC_DEFAULT_ADDR);
    es7210_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
    };
    const audio_codec_if_t *codec_if = es7210_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);
    assert_codec_tdm_order_rows(codec_if);
    audio_codec_delete_codec_if(codec_if);
}

static void test_es8311_order_table_has_expected_tdm_rows(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8311_CODEC_DEFAULT_ADDR);
    es8311_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);
    assert_codec_tdm_order_rows(codec_if);
    audio_codec_delete_codec_if(codec_if);
}

static void test_es8389_order_table_has_expected_tdm_rows(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8389_CODEC_DEFAULT_ADDR);
    es8389_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *codec_if = es8389_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);
    assert_codec_tdm_order_rows(codec_if);
    audio_codec_delete_codec_if(codec_if);
}

static void test_es8311_no_mclk_falls_back_to_low_rate_ratio(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8311_CODEC_DEFAULT_ADDR);
    es8311_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .sys_cfg = {
            .no_mclk = true,
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);
    TEST_ASSERT_NOT_NULL(codec_if->hw_base.set_sysclk);

    esp_codec_dev_sys_clk_info_t clk_info = {
        .sample_rate = 8000,
        .mclk_hz = 2048000,
        .bclk_hz = 512000,
        .total_slot = 2,
    };
    TEST_ESP_OK(codec_if->hw_base.set_sysclk(&codec_if->hw_base, &clk_info));
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = 8000,
        .channel = 2,
        .bits_per_sample = 16,
        .mclk_multiple = 256,
    };
    TEST_ESP_OK(codec_if->hw_base.set_fs(&codec_if->hw_base, &fs, ESP_CODEC_DEV_TYPE_IN_OUT));
    audio_codec_delete_codec_if(codec_if);
}

static void test_es8311_no_mclk_rejects_sample_rate_mismatch(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8311_CODEC_DEFAULT_ADDR);
    es8311_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .sys_cfg = {
            .no_mclk = true,
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);

    esp_codec_dev_sys_clk_info_t clk_info = {
        .sample_rate = 8000,
        .mclk_hz = 2048000,
        .bclk_hz = 512000,
        .total_slot = 2,
    };
    TEST_ESP_OK(codec_if->hw_base.set_sysclk(&codec_if->hw_base, &clk_info));
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = 16000,
        .channel = 2,
        .bits_per_sample = 16,
        .mclk_multiple = 256,
    };
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      codec_if->hw_base.set_fs(&codec_if->hw_base, &fs, ESP_CODEC_DEV_TYPE_IN_OUT));
    audio_codec_delete_codec_if(codec_if);
}

static void test_es8311_set_sysclk_null_uses_legacy_low_rate_fallback(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8311_CODEC_DEFAULT_ADDR);
    es8311_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .sys_cfg = {
            .no_mclk = true,
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);

    esp_codec_dev_sys_clk_info_t clk_info = {
        .sample_rate = 16000,
        .mclk_hz = 4096000,
        .bclk_hz = 2048000,
        .total_slot = 4,
    };
    TEST_ESP_OK(codec_if->hw_base.set_sysclk(&codec_if->hw_base, &clk_info));
    TEST_ESP_OK(codec_if->hw_base.set_sysclk(&codec_if->hw_base, NULL));
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = 8000,
        .channel = 2,
        .bits_per_sample = 16,
        .mclk_multiple = 256,
    };
    TEST_ESP_OK(codec_if->hw_base.set_fs(&codec_if->hw_base, &fs, ESP_CODEC_DEV_TYPE_IN_OUT));
    audio_codec_delete_codec_if(codec_if);
}

static void test_es8389_no_mclk_uses_bus_frame_ratio(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8389_CODEC_DEFAULT_ADDR);
    es8389_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .sys_cfg = {
            .no_mclk = true,
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *codec_if = es8389_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);
    TEST_ASSERT_NOT_NULL(codec_if->hw_base.set_sysclk);

    esp_codec_dev_sys_clk_info_t clk_info = {
        .sample_rate = 8000,
        .mclk_hz = 2048000,
        .bclk_hz = 256000,
        .total_slot = 2,
    };
    TEST_ESP_OK(codec_if->hw_base.set_sysclk(&codec_if->hw_base, &clk_info));
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = 8000,
        .channel = 2,
        .bits_per_sample = 16,
        .mclk_multiple = 256,
    };
    TEST_ESP_OK(codec_if->hw_base.set_fs(&codec_if->hw_base, &fs, ESP_CODEC_DEV_TYPE_IN_OUT));
    TEST_ASSERT_EQUAL_HEX8(TEST_ES8389_RATIO32_AT_8K_REG05, ctrl.reg[TEST_ES8389_CLK_REG05]);
    audio_codec_delete_codec_if(codec_if);
}

static void test_es8389_set_sysclk_null_uses_legacy_frame_ratio(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8389_CODEC_DEFAULT_ADDR);
    es8389_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .sys_cfg = {
            .no_mclk = true,
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *codec_if = es8389_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);

    esp_codec_dev_sys_clk_info_t clk_info = {
        .sample_rate = 8000,
        .mclk_hz = 2048000,
        .bclk_hz = 256000,
        .total_slot = 2,
    };
    TEST_ESP_OK(codec_if->hw_base.set_sysclk(&codec_if->hw_base, &clk_info));
    TEST_ESP_OK(codec_if->hw_base.set_sysclk(&codec_if->hw_base, NULL));
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = 8000,
        .channel = 2,
        .bits_per_sample = 16,
        .mclk_multiple = 256,
    };
    TEST_ESP_OK(codec_if->hw_base.set_fs(&codec_if->hw_base, &fs, ESP_CODEC_DEV_TYPE_IN_OUT));
    TEST_ASSERT_EQUAL_HEX8(TEST_ES8389_RATIO64_AT_8K_REG05, ctrl.reg[TEST_ES8389_CLK_REG05]);
    audio_codec_delete_codec_if(codec_if);
}

static void test_es8389_no_mclk_rejects_sample_rate_mismatch(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8389_CODEC_DEFAULT_ADDR);
    es8389_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .sys_cfg = {
            .no_mclk = true,
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *codec_if = es8389_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);

    esp_codec_dev_sys_clk_info_t clk_info = {
        .sample_rate = 8000,
        .mclk_hz = 2048000,
        .bclk_hz = 256000,
        .total_slot = 2,
    };
    TEST_ESP_OK(codec_if->hw_base.set_sysclk(&codec_if->hw_base, &clk_info));
    uint8_t reg05_before = ctrl.reg[TEST_ES8389_CLK_REG05];
    esp_codec_dev_sample_info_t fs = {
        .sample_rate = 16000,
        .channel = 2,
        .bits_per_sample = 16,
        .mclk_multiple = 256,
    };
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      codec_if->hw_base.set_fs(&codec_if->hw_base, &fs, ESP_CODEC_DEV_TYPE_IN_OUT));
    TEST_ASSERT_EQUAL_HEX8(reg05_before, ctrl.reg[TEST_ES8389_CLK_REG05]);
    audio_codec_delete_codec_if(codec_if);
}

static void test_data_if_map_query_registration_and_unregistration_is_directional(void)
{
    test_bus_data_if_t data_if;
    test_bus_init_data_if(&data_if);

    test_bus_map_query_ctx_t in_ctx = {
        .mapping = {
            .value = ESP_CODEC_DEV_CHANNEL_MAP_6CH(1, 3, 5, 2, 4, 6),
        },
        .ret = ESP_CODEC_DEV_OK,
    };
    test_bus_map_query_ctx_t out_ctx = {
        .mapping = {
            .value = ESP_CODEC_DEV_CHANNEL_MAP_4CH(1, 3, 2, 4),
        },
        .ret = ESP_CODEC_DEV_NOT_SUPPORT,
    };
    const esp_codec_dev_map_query_t in_map_query = {
        .ctx = &in_ctx,
        .resolve_cb = test_bus_map_query_resolve,
    };
    const esp_codec_dev_map_query_t out_map_query = {
        .ctx = &out_ctx,
        .resolve_cb = test_bus_map_query_resolve,
    };

    TEST_ESP_OK(data_if.base.set_map_query(&data_if.base, ESP_CODEC_DEV_TYPE_IN, &in_map_query));
    TEST_ESP_OK(data_if.base.set_map_query(&data_if.base, ESP_CODEC_DEV_TYPE_OUT, &out_map_query));
    TEST_ASSERT_EQUAL_PTR(&in_ctx, data_if.in_map_query.ctx);
    TEST_ASSERT_EQUAL_PTR(test_bus_map_query_resolve, data_if.in_map_query.resolve_cb);
    TEST_ASSERT_EQUAL_PTR(&out_ctx, data_if.out_map_query.ctx);
    TEST_ASSERT_EQUAL_PTR(test_bus_map_query_resolve, data_if.out_map_query.resolve_cb);

    esp_codec_dev_channel_map_t mapping = {0};
    TEST_ESP_OK(data_if.in_map_query.resolve_cb(data_if.in_map_query.ctx, ESP_CODEC_DEV_TYPE_IN, 6, &mapping));
    TEST_ASSERT_EQUAL_INT(1, in_ctx.call_count);
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_TYPE_IN, in_ctx.last_dev_type);
    TEST_ASSERT_EQUAL_UINT8(6, in_ctx.last_total_slot);
    TEST_ASSERT_EQUAL_HEX32(in_ctx.mapping.value, mapping.value);

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_NOT_SUPPORT,
                      data_if.out_map_query.resolve_cb(data_if.out_map_query.ctx, ESP_CODEC_DEV_TYPE_OUT, 4, &mapping));
    TEST_ASSERT_EQUAL_INT(1, out_ctx.call_count);
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_TYPE_OUT, out_ctx.last_dev_type);
    TEST_ASSERT_EQUAL_UINT8(4, out_ctx.last_total_slot);

    TEST_ESP_OK(data_if.base.set_map_query(&data_if.base, ESP_CODEC_DEV_TYPE_IN, NULL));
    TEST_ASSERT_NULL(data_if.in_map_query.ctx);
    TEST_ASSERT_NULL(data_if.in_map_query.resolve_cb);
    TEST_ASSERT_EQUAL_PTR(&out_ctx, data_if.out_map_query.ctx);
    TEST_ASSERT_EQUAL_PTR(test_bus_map_query_resolve, data_if.out_map_query.resolve_cb);
}

static void test_data_if_map_query_registration_rejects_invalid_arguments(void)
{
    test_bus_data_if_t data_if;
    test_bus_init_data_if(&data_if);
    const esp_codec_dev_map_query_t query = {0};

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      data_if.base.set_map_query(NULL, ESP_CODEC_DEV_TYPE_IN, &query));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      data_if.base.set_map_query(&data_if.base, ESP_CODEC_DEV_TYPE_NONE, &query));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      data_if.base.set_map_query(&data_if.base, ESP_CODEC_DEV_TYPE_IN_OUT, &query));
}

static void test_data_if_get_bus_info_is_directional(void)
{
    test_bus_data_if_t data_if;
    test_bus_init_data_if(&data_if);

    esp_codec_dev_bus_info_t bus_info = {0};
    TEST_ESP_OK(data_if.base.get_bus_info(&data_if.base, ESP_CODEC_DEV_TYPE_IN, &bus_info));
    assert_bus_info_equals(&bus_info, &data_if.in_bus);

    TEST_ESP_OK(data_if.base.get_bus_info(&data_if.base, ESP_CODEC_DEV_TYPE_OUT, &bus_info));
    assert_bus_info_equals(&bus_info, &data_if.out_bus);
}

static void test_data_if_get_bus_info_rejects_invalid_arguments(void)
{
    test_bus_data_if_t data_if;
    test_bus_init_data_if(&data_if);
    esp_codec_dev_bus_info_t bus_info = {0};

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      data_if.base.get_bus_info(NULL, ESP_CODEC_DEV_TYPE_IN, &bus_info));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      data_if.base.get_bus_info(&data_if.base, ESP_CODEC_DEV_TYPE_NONE, &bus_info));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      data_if.base.get_bus_info(&data_if.base, ESP_CODEC_DEV_TYPE_IN_OUT, &bus_info));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      data_if.base.get_bus_info(&data_if.base, ESP_CODEC_DEV_TYPE_OUT, NULL));
}

#define TEST_ES7210_MIC1_GAIN_REG   (0x43)
#define TEST_ES7210_MIC2_GAIN_REG   (0x44)
#define TEST_ES7210_MIC3_GAIN_REG   (0x45)
#define TEST_ES7210_MIC4_GAIN_REG   (0x46)
#define TEST_ES7210_MIC_ENABLE_BIT  (0x10)

static void test_es7210_set_adc_label_updates_mask_without_partial_writes(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES7210_CODEC_DEFAULT_ADDR);
    es7210_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .adc_cfg = {
            .label = "FL,FR,NA,NA",
        },
    };
    const audio_codec_if_t *codec_if = es7210_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);
    TEST_ASSERT_NOT_NULL(codec_if->hw_base.set_adc_label);
    TEST_ASSERT_NOT_NULL(codec_if->hw_base.get_adc_label);

    const char *label = NULL;
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,FR,NA,NA", label);

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, "NA,NA,NA,NA"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,FR,NA,NA", label);

    char overlong[AUDIO_HW_ADC_LABEL_MAX_LEN + 8];
    memset(overlong, 'A', sizeof(overlong) - 1);
    overlong[sizeof(overlong) - 1] = '\0';
    overlong[0] = 'F';
    overlong[1] = 'L';
    overlong[2] = ',';
    overlong[3] = 'F';
    overlong[4] = 'R';
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, overlong));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,FR,NA,NA", label);

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FL,FR,SL,SR,RE"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,FR,NA,NA", label);

    TEST_ESP_OK(codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FL,NA,FR,RE"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,NA,FR,RE", label);

    TEST_ESP_OK(codec_if->adc_if->ops.enable(codec_if, true));
    TEST_ASSERT_TRUE((ctrl.reg[TEST_ES7210_MIC1_GAIN_REG] & TEST_ES7210_MIC_ENABLE_BIT) != 0);
    TEST_ASSERT_TRUE((ctrl.reg[TEST_ES7210_MIC2_GAIN_REG] & TEST_ES7210_MIC_ENABLE_BIT) == 0);
    TEST_ASSERT_TRUE((ctrl.reg[TEST_ES7210_MIC3_GAIN_REG] & TEST_ES7210_MIC_ENABLE_BIT) != 0);
    TEST_ASSERT_TRUE((ctrl.reg[TEST_ES7210_MIC4_GAIN_REG] & TEST_ES7210_MIC_ENABLE_BIT) != 0);

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_WRONG_STATE,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FL,FR,NA,NA"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,NA,FR,RE", label);

    TEST_ESP_OK(codec_if->adc_if->ops.enable(codec_if, false));
    audio_codec_delete_codec_if(codec_if);
}

static void test_es8311_set_adc_label_metadata_only(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8311_CODEC_DEFAULT_ADDR);
    es8311_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .adc_cfg = {
            .label = "FL,FR",
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);
    TEST_ASSERT_NOT_NULL(codec_if->hw_base.set_adc_label);

    const char *label = NULL;
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,FR", label);

    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FL,FR,RE"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,FR", label);

    TEST_ESP_OK(codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FL,RE"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,RE", label);

    TEST_ESP_OK(codec_if->adc_if->ops.enable(codec_if, true));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_WRONG_STATE,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FR,FL"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,RE", label);

    TEST_ESP_OK(codec_if->adc_if->ops.enable(codec_if, false));
    audio_codec_delete_codec_if(codec_if);
}

static void test_es7243_set_adc_label_before_first_stream(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES7243_CODEC_DEFAULT_ADDR);
    es7243_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .adc_cfg = {
            .label = "FL,FR",
        },
    };
    const audio_codec_if_t *codec_if = es7243_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);
    TEST_ASSERT_NOT_NULL(codec_if->hw_base.set_adc_label);

    const char *label = NULL;
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,FR", label);
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, "NA,NA"));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FL,FR,RE"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,FR", label);

    TEST_ESP_OK(codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FL,RE"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,RE", label);

    TEST_ESP_OK(codec_if->adc_if->ops.enable(codec_if, true));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_WRONG_STATE,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FR,FL"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,RE", label);

    TEST_ESP_OK(codec_if->adc_if->ops.enable(codec_if, false));
    TEST_ESP_OK(codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FR,FL"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FR,FL", label);
    audio_codec_delete_codec_if(codec_if);
}

static void test_es7243e_set_adc_label_before_first_stream(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES7243E_CODEC_DEFAULT_ADDR);
    es7243e_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .adc_cfg = {
            .label = "FL,FR",
        },
    };
    const audio_codec_if_t *codec_if = es7243e_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);
    TEST_ASSERT_NOT_NULL(codec_if->hw_base.set_adc_label);

    const char *label = NULL;
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,FR", label);
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, "NA,NA"));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FL,FR,RE"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,FR", label);

    TEST_ESP_OK(codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FL,RE"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,RE", label);

    TEST_ESP_OK(codec_if->adc_if->ops.enable(codec_if, true));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_WRONG_STATE,
                      codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FR,FL"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FL,RE", label);

    TEST_ESP_OK(codec_if->adc_if->ops.enable(codec_if, false));
    TEST_ESP_OK(codec_if->hw_base.set_adc_label(&codec_if->hw_base, "FR,FL"));
    TEST_ESP_OK(codec_if->hw_base.get_adc_label(&codec_if->hw_base, &label));
    TEST_ASSERT_EQUAL_STRING("FR,FL", label);
    audio_codec_delete_codec_if(codec_if);
}

TEST_CASE("es7210 order table has expected tdm rows", "[mock][bus_if][codec]")
{
    test_es7210_order_table_has_expected_tdm_rows();
}

TEST_CASE("es8311 order table has expected tdm rows", "[mock][bus_if][codec]")
{
    test_es8311_order_table_has_expected_tdm_rows();
}

TEST_CASE("es8389 order table has expected tdm rows", "[mock][bus_if][codec]")
{
    test_es8389_order_table_has_expected_tdm_rows();
}

TEST_CASE("es8311 no_mclk falls back to low rate ratio", "[mock][bus_if][codec]")
{
    test_es8311_no_mclk_falls_back_to_low_rate_ratio();
}

TEST_CASE("es8311 no_mclk rejects sample rate mismatch", "[mock][bus_if][codec]")
{
    test_es8311_no_mclk_rejects_sample_rate_mismatch();
}

TEST_CASE("es8311 set_sysclk null uses legacy low rate fallback", "[mock][bus_if][codec]")
{
    test_es8311_set_sysclk_null_uses_legacy_low_rate_fallback();
}

TEST_CASE("es8389 no_mclk uses bus frame ratio", "[mock][bus_if][codec]")
{
    test_es8389_no_mclk_uses_bus_frame_ratio();
}

TEST_CASE("es8389 set_sysclk null uses legacy frame ratio", "[mock][bus_if][codec]")
{
    test_es8389_set_sysclk_null_uses_legacy_frame_ratio();
}

TEST_CASE("es8389 no_mclk rejects sample rate mismatch", "[mock][bus_if][codec]")
{
    test_es8389_no_mclk_rejects_sample_rate_mismatch();
}

static void test_es8389_min_frame_bits_requires_64fs_for_high_rate_no_mclk(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8389_CODEC_DEFAULT_ADDR);
    es8389_codec_cfg_t no_mclk_cfg = {
        .ctrl_if = &ctrl.base,
        .sys_cfg = {
            .no_mclk = true,
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *no_mclk_codec = es8389_codec_new(&no_mclk_cfg);
    TEST_ASSERT_NOT_NULL(no_mclk_codec);
    TEST_ASSERT_NOT_NULL(no_mclk_codec->hw_base.get_i2s_req);

    static const struct {
        uint32_t  sample_rate;
        uint16_t  expected_bits;
    } cases[] = {
        {8000, 0},
        {16000, 0},
        {24000, 0},
        {44100, 64},
        {48000, 64},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        esp_codec_dev_sample_info_t fs = {
            .sample_rate = cases[i].sample_rate,
            .channel = 2,
            .bits_per_sample = 16,
            .mclk_multiple = 256,
        };
        esp_codec_dev_i2s_req_t req = {.min_frame_bits = UINT16_MAX};
        TEST_ESP_OK(no_mclk_codec->hw_base.get_i2s_req(&no_mclk_codec->hw_base, &fs,
                                                       ESP_CODEC_DEV_TYPE_IN_OUT, &req));
        TEST_ASSERT_EQUAL_UINT16(cases[i].expected_bits, req.min_frame_bits);
    }
    esp_codec_dev_sample_info_t fs_48k = {
        .sample_rate = 48000,
        .channel = 2,
        .bits_per_sample = 16,
        .mclk_multiple = 256,
    };
    esp_codec_dev_i2s_req_t invalid_req = {0};
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      no_mclk_codec->hw_base.get_i2s_req(&no_mclk_codec->hw_base, &fs_48k,
                                                         ESP_CODEC_DEV_TYPE_NONE, &invalid_req));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      no_mclk_codec->hw_base.get_i2s_req(&no_mclk_codec->hw_base, &fs_48k,
                                                         ESP_CODEC_DEV_TYPE_IN_OUT, NULL));
    audio_codec_delete_codec_if(no_mclk_codec);

    es8389_codec_cfg_t mclk_cfg = {
        .ctrl_if = &ctrl.base,
        .sys_cfg = {
            .no_mclk = false,
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *mclk_codec = es8389_codec_new(&mclk_cfg);
    TEST_ASSERT_NOT_NULL(mclk_codec);
    esp_codec_dev_i2s_req_t req = {.min_frame_bits = UINT16_MAX};
    TEST_ESP_OK(mclk_codec->hw_base.get_i2s_req(&mclk_codec->hw_base, &fs_48k,
                                                ESP_CODEC_DEV_TYPE_IN_OUT, &req));
    TEST_ASSERT_EQUAL_UINT16(0, req.min_frame_bits);
    audio_codec_delete_codec_if(mclk_codec);
}

TEST_CASE("es8389 get_i2s_req requires 64fs only for high rate no_mclk", "[mock][bus_if][codec]")
{
    test_es8389_min_frame_bits_requires_64fs_for_high_rate_no_mclk();
}

static void test_es8311_min_frame_bits_and_64fs_pre_multi(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8311_CODEC_DEFAULT_ADDR);
    es8311_codec_cfg_t no_mclk_cfg = {
        .ctrl_if = &ctrl.base,
        .sys_cfg = {
            .no_mclk = true,
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *no_mclk_codec = es8311_codec_new(&no_mclk_cfg);
    TEST_ASSERT_NOT_NULL(no_mclk_codec);
    TEST_ASSERT_NOT_NULL(no_mclk_codec->hw_base.get_i2s_req);

    static const struct {
        uint32_t  sample_rate;
        uint16_t  expected_min_bits;
    } cases[] = {
        {8000, 64},
        {11025, 64},
        {12000, 64},
        {16000, 64},
        {22050, 0},
        {24000, 0},
        {32000, 0},
        {44100, 0},
        {48000, 0},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        esp_codec_dev_sample_info_t fs = {
            .sample_rate = cases[i].sample_rate,
            .channel = 2,
            .bits_per_sample = 16,
            .mclk_multiple = 256,
        };
        esp_codec_dev_i2s_req_t req = {.min_frame_bits = UINT16_MAX};
        TEST_ESP_OK(no_mclk_codec->hw_base.get_i2s_req(&no_mclk_codec->hw_base, &fs,
                                                       ESP_CODEC_DEV_TYPE_IN_OUT, &req));
        TEST_ASSERT_EQUAL_UINT16(cases[i].expected_min_bits, req.min_frame_bits);

        /* Verify 64fs BCLK (<= 16 kHz) selects x4 (datmp = 2 -> REG02[4:3] = 2), and >= 22.05 kHz 32fs selects x8 (3) */
        uint16_t test_frame_bits = cases[i].expected_min_bits ? cases[i].expected_min_bits : 32U;
        uint8_t expected_datmp = (test_frame_bits == 64U) ? 2U : 3U;
        esp_codec_dev_sys_clk_info_t clk_info = {
            .sample_rate = cases[i].sample_rate,
            .mclk_hz = cases[i].sample_rate * 256U,
            .bclk_hz = cases[i].sample_rate * test_frame_bits,
            .total_slot = 2,
        };
        TEST_ESP_OK(no_mclk_codec->hw_base.set_sysclk(&no_mclk_codec->hw_base, &clk_info));
        TEST_ESP_OK(no_mclk_codec->hw_base.set_fs(&no_mclk_codec->hw_base, &fs, ESP_CODEC_DEV_TYPE_IN_OUT));
        TEST_ASSERT_EQUAL_HEX8(expected_datmp << 3, ctrl.reg[0x02] & (0x03 << 3));
    }
    esp_codec_dev_sample_info_t fs_16k = {
        .sample_rate = 16000,
        .channel = 2,
        .bits_per_sample = 16,
        .mclk_multiple = 256,
    };
    esp_codec_dev_i2s_req_t invalid_req = {0};
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      no_mclk_codec->hw_base.get_i2s_req(&no_mclk_codec->hw_base, &fs_16k,
                                                         ESP_CODEC_DEV_TYPE_NONE, &invalid_req));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_INVALID_ARG,
                      no_mclk_codec->hw_base.get_i2s_req(&no_mclk_codec->hw_base, &fs_16k,
                                                         ESP_CODEC_DEV_TYPE_IN_OUT, NULL));
    audio_codec_delete_codec_if(no_mclk_codec);

    es8311_codec_cfg_t mclk_cfg = {
        .ctrl_if = &ctrl.base,
        .sys_cfg = {
            .no_mclk = false,
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *mclk_codec = es8311_codec_new(&mclk_cfg);
    TEST_ASSERT_NOT_NULL(mclk_codec);
    esp_codec_dev_i2s_req_t req = {.min_frame_bits = UINT16_MAX};
    TEST_ESP_OK(mclk_codec->hw_base.get_i2s_req(&mclk_codec->hw_base, &fs_16k,
                                                ESP_CODEC_DEV_TYPE_IN_OUT, &req));
    TEST_ASSERT_EQUAL_UINT16(0, req.min_frame_bits);
    audio_codec_delete_codec_if(mclk_codec);
}

TEST_CASE("es8311 get_i2s_req requires 64fs in no_mclk mode", "[mock][bus_if][codec]")
{
    test_es8311_min_frame_bits_and_64fs_pre_multi();
}

static void test_es8311_no_mclk_uses_coeff_table_and_rejects_unsupported_bclk(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8311_CODEC_DEFAULT_ADDR);
    es8311_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .sys_cfg = {
            .no_mclk = true,
        },
        .pa_cfg = {
            .pa_pin = -1,
        },
    };
    const audio_codec_if_t *codec_if = es8311_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);

    esp_codec_dev_sample_info_t fs = {
        .sample_rate = 8000,
        .channel = 2,
        .bits_per_sample = 16,
        .mclk_multiple = 256,
    };

    /* 8 kHz 128fs (1024 kHz) matches coeff_div[] with pre_div = 1, pre_multi = 2 (datmp = 1 -> 1 << 3) */
    esp_codec_dev_sys_clk_info_t clk_128fs = {
        .sample_rate = 8000,
        .mclk_hz = 2048000,
        .bclk_hz = 1024000,
        .total_slot = 4,
    };
    TEST_ESP_OK(codec_if->hw_base.set_sysclk(&codec_if->hw_base, &clk_128fs));
    TEST_ESP_OK(codec_if->hw_base.set_fs(&codec_if->hw_base, &fs, ESP_CODEC_DEV_TYPE_IN_OUT));
    TEST_ASSERT_EQUAL_HEX8(((1U - 1U) << 5) | (1U << 3), ctrl.reg[0x02] & 0xF8U);

    /* 8 kHz 80fs (640 kHz) has no coeff_div[] entry and returns ESP_CODEC_DEV_NOT_SUPPORT */
    esp_codec_dev_sys_clk_info_t clk_80fs = {
        .sample_rate = 8000,
        .mclk_hz = 2048000,
        .bclk_hz = 640000,
        .total_slot = 4,
    };
    TEST_ESP_OK(codec_if->hw_base.set_sysclk(&codec_if->hw_base, &clk_80fs));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_NOT_SUPPORT,
                      codec_if->hw_base.set_fs(&codec_if->hw_base, &fs, ESP_CODEC_DEV_TYPE_IN_OUT));

    audio_codec_delete_codec_if(codec_if);
}

TEST_CASE("es8311 no_mclk uses coeff table and rejects unsupported bclk", "[mock][bus_if][codec]")
{
    test_es8311_no_mclk_uses_coeff_table_and_rejects_unsupported_bclk();
}

TEST_CASE("data if map query registration is directional", "[mock][bus_if]")
{
    test_data_if_map_query_registration_and_unregistration_is_directional();
}

TEST_CASE("data if map query registration rejects invalid arguments", "[mock][bus_if]")
{
    test_data_if_map_query_registration_rejects_invalid_arguments();
}

TEST_CASE("data if bus info query is directional", "[mock][bus_if]")
{
    test_data_if_get_bus_info_is_directional();
}

TEST_CASE("data if bus info query rejects invalid arguments", "[mock][bus_if]")
{
    test_data_if_get_bus_info_rejects_invalid_arguments();
}

typedef struct {
    audio_codec_gpio_if_t  base;
    int                    setup_count;
    int                    set_count;
    int16_t                last_pin;
    bool                   pin_level[64];
} test_mock_gpio_t;

static int _mock_gpio_setup(int16_t gpio, audio_gpio_dir_t dir, audio_gpio_mode_t mode)
{
    (void)dir;
    (void)mode;
    return gpio >= 0 ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_INVALID_ARG;
}

static int _mock_gpio_set(int16_t gpio, bool high)
{
    (void)high;
    return gpio >= 0 ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_INVALID_ARG;
}

static test_mock_gpio_t *s_mock_gpio_ctx;

static int _tracked_gpio_setup(int16_t gpio, audio_gpio_dir_t dir, audio_gpio_mode_t mode)
{
    (void)dir;
    (void)mode;
    if (s_mock_gpio_ctx) {
        s_mock_gpio_ctx->setup_count++;
        s_mock_gpio_ctx->last_pin = gpio;
    }
    return _mock_gpio_setup(gpio, dir, mode);
}

static int _tracked_gpio_set(int16_t gpio, bool high)
{
    if (s_mock_gpio_ctx) {
        s_mock_gpio_ctx->set_count++;
        s_mock_gpio_ctx->last_pin = gpio;
        if (gpio >= 0 && gpio < 64) {
            s_mock_gpio_ctx->pin_level[gpio] = high;
        }
    }
    return _mock_gpio_set(gpio, high);
}

static void test_es7243e_negative_gain_clamps_to_zero(void)
{
    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES7243E_CODEC_DEFAULT_ADDR);
    es7243e_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
    };
    const audio_codec_if_t *codec_if = es7243e_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec_if);

    TEST_ESP_OK(codec_if->adc_if->ops.set_vol(codec_if, 0x03, -3.0f));
    TEST_ASSERT_EQUAL_HEX8(0x10, ctrl.reg[0x20]);
    TEST_ASSERT_EQUAL_HEX8(0x10, ctrl.reg[0x21]);

    audio_codec_delete_codec_if(codec_if);
}

static int _es8311_fail_mute_write(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len, void *data, int data_len)
{
    if (reg == 0x31) {
        return ESP_CODEC_DEV_WRITE_FAIL;
    }
    return test_codec_ctrl_write_reg(ctrl, reg, reg_len, data, data_len);
}

static void test_es8311_pa_setup_after_adc_and_enable_failure(void)
{
    test_mock_gpio_t gpio = {0};
    gpio.base.setup = _tracked_gpio_setup;
    gpio.base.set = _tracked_gpio_set;
    gpio.pin_level[5] = true;
    s_mock_gpio_ctx = &gpio;

    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8311_CODEC_DEFAULT_ADDR);
    es8311_codec_cfg_t adc_cfg = {
        .ctrl_if = &ctrl.base,
        .gpio_if = &gpio.base,
        .pa_cfg = {.pa_pin = -1, .pa_active_low = false},
    };
    const audio_codec_if_t *adc = es8311_codec_new(&adc_cfg);
    TEST_ASSERT_NOT_NULL(adc);
    TEST_ASSERT_EQUAL_INT(0, gpio.setup_count);
    TEST_ASSERT_TRUE(gpio.pin_level[5]);

    /* Creating DAC instance after ADC must still initialize and disable PA */
    es8311_codec_cfg_t dac_cfg = {
        .ctrl_if = &ctrl.base,
        .gpio_if = &gpio.base,
        .pa_cfg = {.pa_pin = 5, .pa_active_low = false},
    };
    const audio_codec_if_t *dac = es8311_codec_new(&dac_cfg);
    TEST_ASSERT_NOT_NULL(dac);
    TEST_ASSERT_GREATER_THAN_INT(0, gpio.setup_count);
    TEST_ASSERT_FALSE(gpio.pin_level[5]);

    TEST_ESP_OK(dac->dac_if->ops.enable(dac, true));
    TEST_ASSERT_TRUE(gpio.pin_level[5]);

    /* If unmute fails during dac enable on a fresh codec, PA must be disabled */
    TEST_ESP_OK(dac->dac_if->ops.enable(dac, false));
    TEST_ASSERT_FALSE(gpio.pin_level[5]);
    ctrl.base.write_reg = _es8311_fail_mute_write;
    TEST_ASSERT_NOT_EQUAL(ESP_CODEC_DEV_OK, dac->dac_if->ops.enable(dac, true));
    TEST_ASSERT_FALSE(gpio.pin_level[5]);
    ctrl.base.write_reg = test_codec_ctrl_write_reg;

    audio_codec_delete_codec_if(dac);
    audio_codec_delete_codec_if(adc);
    s_mock_gpio_ctx = NULL;
}

TEST_CASE("es7243e - negative gain clamps register to zero", "[mock][bus_if][codec]")
{
    test_es7243e_negative_gain_clamps_to_zero();
}

TEST_CASE("es8311 - DAC instance sets up PA after ADC and enable failure disables PA", "[mock][bus_if][codec]")
{
    test_es8311_pa_setup_after_adc_and_enable_failure();
}

TEST_CASE("es7210 set_adc_label updates mask without partial writes", "[mock][bus_if][codec][adc_label]")
{
    test_es7210_set_adc_label_updates_mask_without_partial_writes();
}

TEST_CASE("es8311 set_adc_label metadata only", "[mock][bus_if][codec][adc_label]")
{
    test_es8311_set_adc_label_metadata_only();
}

TEST_CASE("es7243 set_adc_label works before first stream", "[mock][bus_if][codec][adc_label]")
{
    test_es7243_set_adc_label_before_first_stream();
}

static int _cjc8910_fail_mute_write(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len, void *data, int data_len)
{
    if (reg == 0x0A) {
        return ESP_CODEC_DEV_WRITE_FAIL;
    }
    return test_codec_ctrl_write_reg(ctrl, reg, reg_len, data, data_len);
}

static void test_cjc8910_disable_failure_allows_reopen_recovery(void)
{
    test_mock_gpio_t gpio = {0};
    gpio.base.setup = _tracked_gpio_setup;
    gpio.base.set = _tracked_gpio_set;
    s_mock_gpio_ctx = &gpio;

    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, CJC8910_CODEC_DEFAULT_ADDR);
    cjc8910_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .gpio_if = &gpio.base,
        .pa_cfg = {.pa_pin = 5, .pa_active_low = false},
    };
    const audio_codec_if_t *codec = cjc8910_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec);
    TEST_ASSERT_FALSE(gpio.pin_level[5]);

    TEST_ESP_OK(codec->dac_if->ops.enable(codec, true));
    TEST_ASSERT_TRUE(gpio.pin_level[5]);
    TEST_ASSERT_EQUAL_HEX8(0x00, ctrl.reg[0x0A] & (1 << 3));

    /* Simulate mute register write failure during disable after PA was turned off */
    ctrl.base.write_reg = _cjc8910_fail_mute_write;
    TEST_ASSERT_NOT_EQUAL(ESP_CODEC_DEV_OK, codec->dac_if->ops.enable(codec, false));
    TEST_ASSERT_FALSE(gpio.pin_level[5]);

    /* Once bus recovers, re-enabling must re-enable PA and clear mute */
    ctrl.base.write_reg = test_codec_ctrl_write_reg;
    ctrl.reg[0x0A] |= (1 << 3);
    TEST_ESP_OK(codec->dac_if->ops.enable(codec, true));
    TEST_ASSERT_TRUE(gpio.pin_level[5]);
    TEST_ASSERT_EQUAL_HEX8(0x00, ctrl.reg[0x0A] & (1 << 3));

    audio_codec_delete_codec_if(codec);
    s_mock_gpio_ctx = NULL;
}

TEST_CASE("es7243e set_adc_label works before first stream", "[mock][bus_if][codec][adc_label]")
{
    test_es7243e_set_adc_label_before_first_stream();
}

TEST_CASE("cjc8910 - disable mute failure still allows reopen to restore PA", "[mock][bus_if][codec]")
{
    test_cjc8910_disable_failure_allows_reopen_recovery();
}

#if CONFIG_CODEC_ES8156_SUPPORT
static int _es8156_fail_mute_write(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len, void *data, int data_len)
{
    if (reg == 0x13) {
        return ESP_CODEC_DEV_WRITE_FAIL;
    }
    return test_codec_ctrl_write_reg(ctrl, reg, reg_len, data, data_len);
}

static void test_es8156_disable_failure_allows_reopen_recovery(void)
{
    test_mock_gpio_t gpio = {0};
    gpio.base.setup = _tracked_gpio_setup;
    gpio.base.set = _tracked_gpio_set;
    s_mock_gpio_ctx = &gpio;

    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8156_CODEC_DEFAULT_ADDR);
    es8156_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .gpio_if = &gpio.base,
        .pa_cfg = {.pa_pin = 5, .pa_active_low = false},
    };
    const audio_codec_if_t *codec = es8156_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec);

    TEST_ESP_OK(codec->dac_if->ops.enable(codec, true));
    TEST_ASSERT_TRUE(gpio.pin_level[5]);

    ctrl.base.write_reg = _es8156_fail_mute_write;
    TEST_ASSERT_NOT_EQUAL(ESP_CODEC_DEV_OK, codec->dac_if->ops.enable(codec, false));
    TEST_ASSERT_FALSE(gpio.pin_level[5]);

    ctrl.base.write_reg = test_codec_ctrl_write_reg;
    TEST_ESP_OK(codec->dac_if->ops.enable(codec, true));
    TEST_ASSERT_TRUE(gpio.pin_level[5]);

    audio_codec_delete_codec_if(codec);
    s_mock_gpio_ctx = NULL;
}

TEST_CASE("es8156 - disable mute failure still allows reopen to restore PA", "[mock][bus_if][codec]")
{
    test_es8156_disable_failure_allows_reopen_recovery();
}
#endif  /* CONFIG_CODEC_ES8156_SUPPORT */

#if CONFIG_CODEC_ES8388_SUPPORT
static int _es8388_fail_mute_write(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len, void *data, int data_len)
{
    if (reg == 0x19) {
        return ESP_CODEC_DEV_WRITE_FAIL;
    }
    return test_codec_ctrl_write_reg(ctrl, reg, reg_len, data, data_len);
}

static void test_es8388_disable_failure_allows_reopen_recovery(void)
{
    test_mock_gpio_t gpio = {0};
    gpio.base.setup = _tracked_gpio_setup;
    gpio.base.set = _tracked_gpio_set;
    s_mock_gpio_ctx = &gpio;

    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, ES8388_CODEC_DEFAULT_ADDR);
    es8388_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .gpio_if = &gpio.base,
        .pa_cfg = {.pa_pin = 5, .pa_active_low = false},
    };
    const audio_codec_if_t *codec = es8388_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec);

    TEST_ESP_OK(codec->dac_if->ops.enable(codec, true));
    TEST_ASSERT_TRUE(gpio.pin_level[5]);

    ctrl.base.write_reg = _es8388_fail_mute_write;
    TEST_ASSERT_NOT_EQUAL(ESP_CODEC_DEV_OK, codec->dac_if->ops.enable(codec, false));
    TEST_ASSERT_FALSE(gpio.pin_level[5]);

    ctrl.base.write_reg = test_codec_ctrl_write_reg;
    TEST_ESP_OK(codec->dac_if->ops.enable(codec, true));
    TEST_ASSERT_TRUE(gpio.pin_level[5]);

    audio_codec_delete_codec_if(codec);
    s_mock_gpio_ctx = NULL;
}

TEST_CASE("es8388 - disable mute failure still allows reopen to restore PA", "[mock][bus_if][codec]")
{
    test_es8388_disable_failure_allows_reopen_recovery();
}
#endif  /* CONFIG_CODEC_ES8388_SUPPORT */

#if CONFIG_CODEC_AW88298_SUPPORT
static uint16_t s_aw88298_regs[TEST_CTRL_REG_COUNT];
static int16_t s_aw88298_test_reset_pin = 6;

static int _aw88298_fail_if_in_reset_write(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len,
                                           void *data, int data_len)
{
    (void)ctrl;
    (void)reg_len;
    if (s_mock_gpio_ctx && s_aw88298_test_reset_pin >= 0 &&
        s_mock_gpio_ctx->pin_level[s_aw88298_test_reset_pin] == false) {
        return ESP_CODEC_DEV_WRITE_FAIL;
    }
    if (data == NULL || reg < 0 || reg >= TEST_CTRL_REG_COUNT || data_len != 2) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    memcpy(&s_aw88298_regs[reg], data, sizeof(uint16_t));
    return ESP_CODEC_DEV_OK;
}

static int _aw88298_fail_if_in_reset_read(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len,
                                          void *data, int data_len)
{
    (void)ctrl;
    (void)reg_len;
    if (s_mock_gpio_ctx && s_aw88298_test_reset_pin >= 0 &&
        s_mock_gpio_ctx->pin_level[s_aw88298_test_reset_pin] == false) {
        return ESP_CODEC_DEV_READ_FAIL;
    }
    if (data == NULL || reg < 0 || reg >= TEST_CTRL_REG_COUNT || data_len != 2) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    memcpy(data, &s_aw88298_regs[reg], sizeof(uint16_t));
    return ESP_CODEC_DEV_OK;
}

static void _aw88298_verify_reopen_with_reset_pin(int16_t reset_pin)
{
    memset(s_aw88298_regs, 0, sizeof(s_aw88298_regs));
    test_mock_gpio_t gpio = {0};
    gpio.base.setup = _tracked_gpio_setup;
    gpio.base.set = _tracked_gpio_set;
    s_aw88298_test_reset_pin = reset_pin;
    s_mock_gpio_ctx = &gpio;

    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, AW88298_CODEC_DEFAULT_ADDR);
    ctrl.base.write_reg = _aw88298_fail_if_in_reset_write;
    ctrl.base.read_reg = _aw88298_fail_if_in_reset_read;
    aw88298_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .gpio_if = &gpio.base,
        .reset_cfg = {.reset_pin = reset_pin, .reset_active_low = true},
    };
    const audio_codec_if_t *codec = aw88298_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec);
    TEST_ASSERT_GREATER_THAN_INT(0, gpio.setup_count);
    TEST_ASSERT_EQUAL_INT(reset_pin, gpio.last_pin);
    TEST_ASSERT_TRUE(gpio.pin_level[reset_pin]);

    const audio_codec_data_if_t *data_if = my_codec_data_new();
    TEST_ASSERT_NOT_NULL(data_if);
    esp_codec_dev_cfg_t dev_cfg = {
        .codec_if = codec,
        .data_if = data_if,
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
    };
    esp_codec_dev_handle_t dev = esp_codec_dev_new(&dev_cfg);
    TEST_ASSERT_NOT_NULL(dev);

    esp_codec_dev_sample_info_t fs1 = {.sample_rate = 16000, .bits_per_sample = 16, .channel = 2};
    TEST_ESP_OK(esp_codec_dev_open(dev, &fs1));
    TEST_ASSERT_TRUE(gpio.pin_level[reset_pin]);
    TEST_ASSERT_EQUAL_HEX8(0x03, ((const uint8_t *)&s_aw88298_regs[0x06])[1]);

    TEST_ESP_OK(esp_codec_dev_close(dev));
    TEST_ASSERT_TRUE(gpio.pin_level[reset_pin]);

    esp_codec_dev_sample_info_t fs2 = {.sample_rate = 48000, .bits_per_sample = 24, .channel = 2};
    TEST_ESP_OK(esp_codec_dev_open(dev, &fs2));
    TEST_ASSERT_TRUE(gpio.pin_level[reset_pin]);
    TEST_ASSERT_EQUAL_HEX8(0x98, ((const uint8_t *)&s_aw88298_regs[0x06])[1]);

    esp_codec_dev_delete(dev);
    audio_codec_delete_codec_if(codec);
    audio_codec_delete_data_if(data_if);
    s_mock_gpio_ctx = NULL;
}

TEST_CASE("aw88298 - reopen keeps reset pin released and supports gpio0", "[mock][bus_if][codec]")
{
    _aw88298_verify_reopen_with_reset_pin(6);
    _aw88298_verify_reopen_with_reset_pin(0);
}
#endif  /* CONFIG_CODEC_AW88298_SUPPORT */

#if CONFIG_CODEC_TAS5805M_SUPPORT
static int _tas5805m_nop_write(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len,
                               void *data, int data_len)
{
    (void)ctrl;
    (void)reg;
    (void)reg_len;
    (void)data;
    (void)data_len;
    return ESP_CODEC_DEV_OK;
}

static int _tas5805m_nop_read(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len,
                              void *data, int data_len)
{
    (void)ctrl;
    (void)reg;
    (void)reg_len;
    if (data != NULL && data_len > 0) {
        memset(data, 0, (size_t)data_len);
    }
    return ESP_CODEC_DEV_OK;
}

TEST_CASE("tas5805m - reset pin 0 triggers reset pulse", "[mock][bus_if][codec]")
{
    test_mock_gpio_t gpio = {0};
    gpio.base.setup = _tracked_gpio_setup;
    gpio.base.set = _tracked_gpio_set;
    s_mock_gpio_ctx = &gpio;

    test_codec_ctrl_t ctrl = {0};
    test_codec_ctrl_init(&ctrl, TAS5805M_CODEC_DEFAULT_ADDR);
    ctrl.base.write_reg = _tas5805m_nop_write;
    ctrl.base.read_reg = _tas5805m_nop_read;
    tas5805m_codec_cfg_t cfg = {
        .ctrl_if = &ctrl.base,
        .gpio_if = &gpio.base,
        .reset_cfg = {.reset_pin = 0, .reset_active_low = true},
    };
    const audio_codec_if_t *codec = tas5805m_codec_new(&cfg);
    TEST_ASSERT_NOT_NULL(codec);
    TEST_ASSERT_GREATER_THAN_INT(0, gpio.setup_count);
    TEST_ASSERT_EQUAL_INT(0, gpio.last_pin);
    TEST_ASSERT_TRUE(gpio.pin_level[0]);

    audio_codec_delete_codec_if(codec);
    s_mock_gpio_ctx = NULL;
}
#endif  /* CONFIG_CODEC_TAS5805M_SUPPORT */

TEST_CASE("spi ctrl rejects SPI1_HOST", "[mock][bus_if][spi]")
{
    audio_codec_spi_cfg_t spi_cfg = {
        .spi_port = SPI1_HOST,
        .cs_pin = 10,
        .clock_speed = 1000000,
    };
    TEST_ASSERT_NULL(audio_codec_new_spi_ctrl(&spi_cfg));
}

TEST_CASE("vad init ignores unowned pre-enabled I2S and protects active stream", "[mock][bus_if][vad]")
{
    i2s_chan_handle_t tx_chan = NULL;
    i2s_chan_handle_t rx_chan = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    TEST_ESP_OK(i2s_new_channel(&chan_cfg, &tx_chan, &rx_chan));

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(48000),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = I2S_GPIO_UNUSED,
            .ws = I2S_GPIO_UNUSED,
            .dout = I2S_GPIO_UNUSED,
            .din = I2S_GPIO_UNUSED,
        },
    };
    TEST_ESP_OK(i2s_channel_init_std_mode(tx_chan, &std_cfg));
    TEST_ESP_OK(i2s_channel_init_std_mode(rx_chan, &std_cfg));
    /* Pre-enable both channels without opening any codec_dev stream (e.g. board init). */
    TEST_ESP_OK(i2s_channel_enable(tx_chan));
    TEST_ESP_OK(i2s_channel_enable(rx_chan));

    audio_codec_i2s_cfg_t dac_i2s_cfg = {
        .port = I2S_NUM_0,
        .tx_handle = tx_chan,
    };
    audio_codec_i2s_cfg_t adc_i2s_cfg = {
        .port = I2S_NUM_0,
        .rx_handle = rx_chan,
        .tx_handle = tx_chan,
    };
    const audio_codec_data_if_t *dac_data = audio_codec_new_i2s_data(&dac_i2s_cfg);
    const audio_codec_data_if_t *adc_data = audio_codec_new_i2s_data(&adc_i2s_cfg);
    TEST_ASSERT_NOT_NULL(dac_data);
    TEST_ASSERT_NOT_NULL(adc_data);

    const audio_codec_ctrl_if_t *ctrl = my_codec_ctrl_new();
    const audio_codec_gpio_if_t *gpio = audio_codec_new_gpio();
    TEST_ASSERT_NOT_NULL(ctrl);
    TEST_ASSERT_NOT_NULL(gpio);
    my_codec_cfg_t codec_cfg = {
        .ctrl_if = ctrl,
        .gpio_if = gpio,
    };
    const audio_codec_if_t *dac_codec = my_codec_new(&codec_cfg);
    const audio_codec_if_t *adc_codec = my_codec_new(&codec_cfg);
    TEST_ASSERT_NOT_NULL(dac_codec);
    TEST_ASSERT_NOT_NULL(adc_codec);

    esp_codec_dev_cfg_t dac_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_OUT,
        .codec_if = dac_codec,
        .data_if = dac_data,
    };
    esp_codec_dev_cfg_t adc_cfg = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = adc_codec,
        .data_if = adc_data,
    };
    esp_codec_dev_handle_t dac_dev = esp_codec_dev_new(&dac_cfg);
    esp_codec_dev_handle_t adc_dev = esp_codec_dev_new(&adc_cfg);
    TEST_ASSERT_NOT_NULL(dac_dev);
    TEST_ASSERT_NOT_NULL(adc_dev);

    /* Unowned pre-enabled 48 kHz I2S must not block 16 kHz VAD initialization. */
    esp_audio_hw_vad_cfg_t vad_16k = ESP_AUDIO_HW_VAD_CFG_DEFAULT();
    vad_16k.sample_rate = 16000;
    vad_16k.bits_per_sample = 16;
    vad_16k.channel_num = 2;
    vad_16k.ref_clk_hz = 16000U * 256U;
    TEST_ESP_OK(esp_audio_hw_vad_init(adc_dev, &vad_16k));

    /* Once a peer codec_dev stream is open and running at 48 kHz, a mismatched
     * VAD rate must still be rejected while a matching rate is accepted. */
    esp_codec_dev_sample_info_t dac_fs = {
        .sample_rate = 48000,
        .bits_per_sample = 16,
        .channel = 2,
        .channel_mask = 0x03,
        .mclk_multiple = 256,
    };
    TEST_ESP_OK(esp_codec_dev_open(dac_dev, &dac_fs));
    TEST_ASSERT_EQUAL(ESP_CODEC_DEV_WRONG_STATE, esp_audio_hw_vad_init(adc_dev, &vad_16k));

    esp_audio_hw_vad_cfg_t vad_48k = vad_16k;
    vad_48k.sample_rate = 48000;
    vad_48k.ref_clk_hz = 48000U * 256U;
    TEST_ESP_OK(esp_audio_hw_vad_init(adc_dev, &vad_48k));

    TEST_ESP_OK(esp_codec_dev_close(dac_dev));
    esp_codec_dev_delete(adc_dev);
    esp_codec_dev_delete(dac_dev);
    audio_codec_delete_codec_if(adc_codec);
    audio_codec_delete_codec_if(dac_codec);
    audio_codec_delete_ctrl_if(ctrl);
    audio_codec_delete_gpio_if(gpio);
    audio_codec_delete_data_if(adc_data);
    audio_codec_delete_data_if(dac_data);

    i2s_chan_info_t info = {0};
    if (i2s_channel_get_info(rx_chan, &info) == ESP_OK && info.is_enabled) {
        TEST_ESP_OK(i2s_channel_disable(rx_chan));
    }
    if (i2s_channel_get_info(tx_chan, &info) == ESP_OK && info.is_enabled) {
        TEST_ESP_OK(i2s_channel_disable(tx_chan));
    }
    TEST_ESP_OK(i2s_del_channel(rx_chan));
    TEST_ESP_OK(i2s_del_channel(tx_chan));
}
