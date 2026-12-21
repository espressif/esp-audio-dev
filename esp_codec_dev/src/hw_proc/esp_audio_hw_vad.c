/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include "esp_log.h"

#include "esp_audio_hw_vad.h"
#include "audio_codec_hw_proc.h"
#include "codec_dev_priv.h"

static const char *TAG = "AUDIO_HW_VAD";

static inline const void *_get_vad_ops(const esp_audio_hw_proc_ops_t *hw_proc)
{
    return hw_proc ? (const void *)hw_proc->vad : NULL;
}

static int esp_audio_hw_vad_resolve(esp_codec_dev_handle_t dev,
                                    const audio_codec_if_t **codec_if,
                                    const esp_audio_hw_vad_t **vad)
{
    int ret = esp_audio_hw_proc_resolve(dev, _get_vad_ops, codec_if, (const void **)vad);
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Failed to resolve VAD ops: ret 0x%x", (unsigned)ret);
    }
    return ret;
}

static int esp_audio_hw_vad_lock_open(const audio_codec_if_t *codec_if)
{
    return esp_audio_hw_proc_lock_open(codec_if, TAG);
}

static bool _vad_input_format(const esp_audio_hw_vad_cfg_t *cfg, esp_codec_dev_sample_info_t *fs)
{
    if (cfg->sample_rate == 0 || cfg->channel_num == 0 || cfg->channel_num > ESP_CODEC_DEV_MAX_BUS_SLOT ||
        cfg->ref_clk_hz % cfg->sample_rate != 0 || cfg->ref_clk_hz / cfg->sample_rate > UINT16_MAX) {
        return false;
    }
    *fs = (esp_codec_dev_sample_info_t) {
        .sample_rate = cfg->sample_rate,
        .bits_per_sample = cfg->bits_per_sample,
        .channel = cfg->channel_num,
        .channel_mask = (uint16_t)((1U << cfg->channel_num) - 1U),
        .mclk_multiple = (int)(cfg->ref_clk_hz / cfg->sample_rate),
    };
    return true;
}

static bool _clock_matches(const esp_codec_dev_sample_info_t *request, const esp_codec_dev_sample_info_t *actual)
{
    return actual->sample_rate == request->sample_rate && actual->bits_per_sample == request->bits_per_sample &&
           actual->channel == request->channel && actual->mclk_multiple > 0 &&
           actual->mclk_multiple <= UINT16_MAX &&
           (request->mclk_multiple == 0 || request->mclk_multiple == actual->mclk_multiple) &&
           (uint64_t)actual->sample_rate * actual->mclk_multiple <= UINT32_MAX;
}

static int _get_active_format(codec_dev_t *dev, esp_codec_dev_sample_info_t *fs)
{
    const audio_codec_data_if_t *data = dev->data_if;
    if (!dev->input_opened && !dev->output_opened) {
        return codec_dev_i2s_get_active_fmt(data, fs);
    }
    /* Keep the application's channel count even if a shared TDM frame has more slots. */
    *fs = dev->fs;
    if (data->get_bus_info) {
        esp_codec_dev_type_t dir = dev->input_opened ? ESP_CODEC_DEV_TYPE_IN : ESP_CODEC_DEV_TYPE_OUT;
        esp_codec_dev_bus_info_t bus = {0};
        int ret = data->get_bus_info(data, dir, &bus);
        if (ret == ESP_CODEC_DEV_OK) {
            if (bus.sample_rate != fs->sample_rate) {
                return ESP_CODEC_DEV_WRONG_STATE;
            }
            fs->mclk_multiple = bus.mclk_multiple;
        } else if (ret != ESP_CODEC_DEV_NOT_SUPPORT) {
            return ret == ESP_CODEC_DEV_NOT_FOUND ? ESP_CODEC_DEV_WRONG_STATE : ret;
        }
    }
    return ESP_CODEC_DEV_OK;
}

static int _vad_prepare_clock(codec_dev_t *dev, esp_codec_dev_sample_info_t *fs, bool *enabled)
{
    const audio_codec_data_if_t *data = dev->data_if;
    if (dev->pending_disable || (data->is_open && !data->is_open(data))) {
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    const esp_codec_dev_sample_info_t request = *fs;
    int ret = _get_active_format(dev, fs);
    if (ret == ESP_CODEC_DEV_OK) {
        return _clock_matches(&request, fs) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRONG_STATE;
    }
    if (ret != ESP_CODEC_DEV_NOT_FOUND) {
        return ret;
    }

    /* A temporary clock transfers no PCM and needs no layout or map query. */
    if (!codec_dev_verify_fs_para(dev, fs) || !_clock_matches(&request, fs)) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    if (!data->set_fmt) {
        return ESP_CODEC_DEV_OK;
    }
    ret = data->set_fmt(data, ESP_CODEC_DEV_TYPE_IN, fs);
    if (ret == ESP_CODEC_DEV_OK && data->enable) {
        ret = data->enable(data, ESP_CODEC_DEV_TYPE_IN, true);
        *enabled = ret == ESP_CODEC_DEV_OK;
    }
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    return _clock_matches(&request, fs) ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_INVALID_ARG;
}

int esp_audio_hw_vad_init(esp_codec_dev_handle_t dev, const esp_audio_hw_vad_cfg_t *cfg)
{
    if (dev == NULL || cfg == NULL) {
        ESP_LOGE(TAG, "Invalid handle or config");
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    const audio_codec_if_t *codec_if = NULL;
    const esp_audio_hw_vad_t *vad = NULL;
    int ret = esp_audio_hw_vad_resolve(dev, &codec_if, &vad);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    if (vad->init == NULL) {
        ESP_LOGE(TAG, "VAD init is not supported");
        return ESP_CODEC_DEV_NOT_SUPPORT;
    }

    esp_codec_dev_sample_info_t fs = {0};
    if (!_vad_input_format(cfg, &fs)) {
        ESP_LOGE(TAG, "Invalid VAD input format or reference clock");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    ret = esp_audio_hw_vad_lock_open(codec_if);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    codec_dev_t *cdev = (codec_dev_t *)dev;
    bool enabled = false;
    ret = _vad_prepare_clock(cdev, &fs, &enabled);
    if (ret == ESP_CODEC_DEV_OK) {
        esp_audio_hw_vad_cfg_t resolved_cfg = *cfg;
        resolved_cfg.ref_clk_hz = fs.sample_rate * (uint32_t)fs.mclk_multiple;
        ret = vad->init(&codec_if->hw_base, &resolved_cfg);
    }
    if (enabled) {
        int stop_ret = codec_dev_disable_data(cdev, ESP_CODEC_DEV_TYPE_IN);
        if (ret == ESP_CODEC_DEV_OK) {
            ret = stop_ret;
        }
    }
    esp_audio_hw_proc_unlock();
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "VAD init failed: ret 0x%x", (unsigned)ret);
    }
    return ret;
}

int esp_audio_hw_vad_enable(esp_codec_dev_handle_t dev, bool enable, bool output_enable)
{
    if (dev == NULL) {
        ESP_LOGE(TAG, "Invalid handle");
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    const audio_codec_if_t *codec_if = NULL;
    const esp_audio_hw_vad_t *vad = NULL;
    int ret = esp_audio_hw_vad_resolve(dev, &codec_if, &vad);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    if (vad->enable == NULL) {
        ESP_LOGE(TAG, "VAD enable is not supported");
        return ESP_CODEC_DEV_NOT_SUPPORT;
    }

    ret = esp_audio_hw_vad_lock_open(codec_if);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    ret = vad->enable(&codec_if->hw_base, enable, output_enable);
    esp_audio_hw_proc_unlock();
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "VAD enable failed: ret 0x%x", (unsigned)ret);
    }
    return ret;
}

int esp_audio_hw_vad_enter_sleep(esp_codec_dev_handle_t dev)
{
    if (dev == NULL) {
        ESP_LOGE(TAG, "Invalid handle");
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    codec_dev_t *codec_dev = (codec_dev_t *)dev;
    if (codec_dev->input_opened || codec_dev->output_opened || codec_dev->pending_disable) {
        ESP_LOGE(TAG, "VAD sleep rejected: audio shutdown incomplete");
        return ESP_CODEC_DEV_WRONG_STATE;
    }

    const audio_codec_if_t *codec_if = NULL;
    const esp_audio_hw_vad_t *vad = NULL;
    int ret = esp_audio_hw_vad_resolve(dev, &codec_if, &vad);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    if (vad->enter_sleep == NULL) {
        ESP_LOGE(TAG, "VAD enter_sleep is not supported");
        return ESP_CODEC_DEV_NOT_SUPPORT;
    }
    ret = esp_audio_hw_proc_lock();
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "Failed to lock hw_proc: ret 0x%x", (unsigned)ret);
        return ret;
    }
    ret = vad->enter_sleep(&codec_if->hw_base);
    esp_audio_hw_proc_unlock();
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "VAD enter_sleep failed: ret 0x%x", (unsigned)ret);
    }
    return ret;
}

int esp_audio_hw_vad_reset(esp_codec_dev_handle_t dev)
{
    if (dev == NULL) {
        ESP_LOGE(TAG, "Invalid handle");
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    const audio_codec_if_t *codec_if = NULL;
    const esp_audio_hw_vad_t *vad = NULL;
    int ret = esp_audio_hw_vad_resolve(dev, &codec_if, &vad);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    if (vad->reset == NULL) {
        ESP_LOGE(TAG, "VAD reset is not supported");
        return ESP_CODEC_DEV_NOT_SUPPORT;
    }

    ret = esp_audio_hw_vad_lock_open(codec_if);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    ret = vad->reset(&codec_if->hw_base);
    esp_audio_hw_proc_unlock();
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "VAD reset failed: ret 0x%x", (unsigned)ret);
    }
    return ret;
}

int esp_audio_hw_vad_get_status(esp_codec_dev_handle_t dev, esp_audio_hw_vad_status_t *status)
{
    if (dev == NULL || status == NULL) {
        ESP_LOGE(TAG, "Invalid handle or status");
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    const audio_codec_if_t *codec_if = NULL;
    const esp_audio_hw_vad_t *vad = NULL;
    int ret = esp_audio_hw_vad_resolve(dev, &codec_if, &vad);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    if (vad->get_status == NULL) {
        ESP_LOGE(TAG, "VAD get_status is not supported");
        return ESP_CODEC_DEV_NOT_SUPPORT;
    }

    ret = esp_audio_hw_vad_lock_open(codec_if);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    ret = vad->get_status(&codec_if->hw_base, status);
    esp_audio_hw_proc_unlock();
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "VAD get_status failed: ret 0x%x", (unsigned)ret);
    }
    return ret;
}

int esp_audio_hw_vad_set_event_cb(esp_codec_dev_handle_t dev, esp_audio_hw_vad_event_cb_t cb, void *arg)
{
    if (dev == NULL) {
        ESP_LOGE(TAG, "Invalid handle");
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    const audio_codec_if_t *codec_if = NULL;
    const esp_audio_hw_vad_t *vad = NULL;
    int ret = esp_audio_hw_vad_resolve(dev, &codec_if, &vad);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    if (vad->set_event_cb == NULL) {
        ESP_LOGE(TAG, "VAD set_event_cb is not supported");
        return ESP_CODEC_DEV_NOT_SUPPORT;
    }

    ret = esp_audio_hw_vad_lock_open(codec_if);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    ret = vad->set_event_cb(&codec_if->hw_base, cb, arg);
    esp_audio_hw_proc_unlock();
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "VAD set_event_cb failed: ret 0x%x", (unsigned)ret);
    }
    return ret;
}

int esp_audio_hw_vad_get_frame_info(esp_codec_dev_handle_t dev, esp_audio_hw_vad_frame_info_t *info)
{
    if (dev == NULL || info == NULL) {
        ESP_LOGE(TAG, "Invalid handle or frame info");
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    const audio_codec_if_t *codec_if = NULL;
    const esp_audio_hw_vad_t *vad = NULL;
    int ret = esp_audio_hw_vad_resolve(dev, &codec_if, &vad);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    if (vad->get_frame_info == NULL) {
        ESP_LOGE(TAG, "VAD get_frame_info is not supported");
        return ESP_CODEC_DEV_NOT_SUPPORT;
    }

    ret = esp_audio_hw_vad_lock_open(codec_if);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    ret = vad->get_frame_info(&codec_if->hw_base, info);
    esp_audio_hw_proc_unlock();
    if (ret != ESP_CODEC_DEV_OK) {
        ESP_LOGE(TAG, "VAD get_frame_info failed: ret 0x%x", (unsigned)ret);
    }
    return ret;
}

int esp_audio_hw_vad_read_frame(esp_codec_dev_handle_t dev, uint8_t *buf, size_t len, size_t *read_len)
{
    /* Clear first so the "no bytes reported on failure" contract holds on every error path */
    if (read_len != NULL) {
        *read_len = 0;
    }
    if (dev == NULL || buf == NULL || read_len == NULL) {
        ESP_LOGE(TAG, "Invalid handle or buffer");
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    const audio_codec_if_t *codec_if = NULL;
    const esp_audio_hw_vad_t *vad = NULL;
    int ret = esp_audio_hw_vad_resolve(dev, &codec_if, &vad);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    if (vad->read_frame == NULL) {
        ESP_LOGE(TAG, "VAD read_frame is not supported");
        return ESP_CODEC_DEV_NOT_SUPPORT;
    }

    ret = esp_audio_hw_vad_lock_open(codec_if);
    if (ret != ESP_CODEC_DEV_OK) {
        return ret;
    }
    ret = vad->read_frame(&codec_if->hw_base, buf, len, read_len);
    esp_audio_hw_proc_unlock();
    if (ret != ESP_CODEC_DEV_OK) {
        /* Keep the documented contract even if a driver left a count behind on failure */
        *read_len = 0;
        ESP_LOGE(TAG, "VAD read_frame failed: ret 0x%x", (unsigned)ret);
    }
    return ret;
}
