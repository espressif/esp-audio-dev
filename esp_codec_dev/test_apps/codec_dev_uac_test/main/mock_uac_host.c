/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <string.h>

#include "mock_uac_host.h"

static mock_uac_host_state_t s_mock;

extern esp_err_t __real_uac_host_install(const uac_host_driver_config_t *config);
extern esp_err_t __real_uac_host_uninstall(void);
extern esp_err_t __real_uac_host_device_open(const uac_host_device_config_t *config,
                                             uac_host_device_handle_t *uac_dev_handle);
extern esp_err_t __real_uac_host_device_close(uac_host_device_handle_t uac_dev_handle);
extern esp_err_t __real_uac_host_get_device_info(uac_host_device_handle_t uac_dev_handle,
                                                 uac_host_dev_info_t *uac_dev_info);
extern esp_err_t __real_uac_host_get_device_alt_param(uac_host_device_handle_t uac_dev_handle,
                                                      uint8_t iface_alt,
                                                      uac_host_dev_alt_param_t *uac_alt_param);
extern esp_err_t __real_uac_host_device_start(uac_host_device_handle_t uac_dev_handle,
                                              const uac_host_stream_config_t *stream_config);
extern esp_err_t __real_uac_host_device_stop(uac_host_device_handle_t uac_dev_handle);
extern esp_err_t __real_uac_host_device_read(uac_host_device_handle_t uac_dev_handle,
                                             uint8_t *data, uint32_t size,
                                             uint32_t *bytes_read, uint32_t timeout);
extern esp_err_t __real_uac_host_device_write(uac_host_device_handle_t uac_dev_handle,
                                              uint8_t *data, uint32_t size, uint32_t timeout);
extern esp_err_t __real_uac_host_device_set_volume(uac_host_device_handle_t uac_dev_handle,
                                                   uint8_t volume);
extern esp_err_t __real_uac_host_device_set_mute(uac_host_device_handle_t uac_dev_handle,
                                                 bool mute);

mock_uac_host_state_t *mock_uac_host_state(void)
{
    return &s_mock;
}

void mock_uac_host_reset(bool enable)
{
    memset(&s_mock, 0, sizeof(s_mock));
    s_mock.enabled = enable;
}

esp_err_t __wrap_uac_host_install(const uac_host_driver_config_t *config)
{
    if (!s_mock.enabled) {
        return __real_uac_host_install(config);
    }
    if (s_mock.installed) {
        return ESP_ERR_INVALID_STATE;
    }
    s_mock.installed = true;
    s_mock.drv_cb = config ? config->callback : NULL;
    s_mock.drv_arg = config ? config->callback_arg : NULL;
    return ESP_OK;
}

esp_err_t __wrap_uac_host_uninstall(void)
{
    if (!s_mock.enabled) {
        return __real_uac_host_uninstall();
    }
    if (s_mock.open_count > 0) {
        return ESP_ERR_INVALID_STATE;
    }
    s_mock.installed = false;
    s_mock.drv_cb = NULL;
    s_mock.drv_arg = NULL;
    return ESP_OK;
}

esp_err_t __wrap_uac_host_device_open(const uac_host_device_config_t *config,
                                      uac_host_device_handle_t *uac_dev_handle)
{
    if (!s_mock.enabled) {
        return __real_uac_host_device_open(config, uac_dev_handle);
    }
    if (config == NULL || uac_dev_handle == NULL || !s_mock.installed) {
        return ESP_ERR_INVALID_ARG;
    }
    int idx = (config->iface_num == 1) ? 0 : 1;
    if (s_mock.handles[idx].in_use) {
        return ESP_ERR_INVALID_STATE;
    }
    s_mock.handles[idx].in_use = true;
    s_mock.handles[idx].started = false;
    s_mock.handles[idx].addr = config->addr;
    s_mock.handles[idx].iface_num = config->iface_num;
    s_mock.handles[idx].buffer_size = config->buffer_size;
    s_mock.handles[idx].cb = config->callback;
    s_mock.handles[idx].cb_arg = config->callback_arg;
    s_mock.open_count++;
    *uac_dev_handle = (uac_host_device_handle_t)&s_mock.handles[idx];
    return ESP_OK;
}

esp_err_t __wrap_uac_host_device_close(uac_host_device_handle_t uac_dev_handle)
{
    if (!s_mock.enabled) {
        return __real_uac_host_device_close(uac_dev_handle);
    }
    mock_uac_handle_t *h = (mock_uac_handle_t *)uac_dev_handle;
    if (h == NULL || !h->in_use) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_mock.close_ret != ESP_OK) {
        return s_mock.close_ret;
    }
    h->in_use = false;
    h->started = false;
    s_mock.close_count++;
    if (s_mock.open_count > 0) {
        s_mock.open_count--;
    }
    return ESP_OK;
}

esp_err_t __wrap_uac_host_get_device_info(uac_host_device_handle_t uac_dev_handle,
                                          uac_host_dev_info_t *uac_dev_info)
{
    if (!s_mock.enabled) {
        return __real_uac_host_get_device_info(uac_dev_handle, uac_dev_info);
    }
    mock_uac_handle_t *h = (mock_uac_handle_t *)uac_dev_handle;
    if (h == NULL || uac_dev_info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(uac_dev_info, 0, sizeof(*uac_dev_info));
    uac_dev_info->addr = h->addr;
    uac_dev_info->iface_num = h->iface_num;
    uac_dev_info->iface_alt_num = s_mock.many_alts ? 4 : 1;
    return ESP_OK;
}

esp_err_t __wrap_uac_host_get_device_alt_param(uac_host_device_handle_t uac_dev_handle,
                                               uint8_t iface_alt,
                                               uac_host_dev_alt_param_t *uac_alt_param)
{
    if (!s_mock.enabled) {
        return __real_uac_host_get_device_alt_param(uac_dev_handle, iface_alt, uac_alt_param);
    }
    if (uac_dev_handle == NULL || uac_alt_param == NULL || iface_alt == 0 ||
        iface_alt > (s_mock.many_alts ? 4 : 1)) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(uac_alt_param, 0, sizeof(*uac_alt_param));
    uac_alt_param->format = 1;
    if (s_mock.many_alts) {
        /* Continuous range avoids exceeding small UAC_FREQ_NUM_MAX configs while still
         * generating >32 capabilities across 4 alt settings so truncation and select_alt
         * fallback are exercised cleanly without overflowing sample_freq[]. */
        uac_alt_param->channels = iface_alt;
        uac_alt_param->subframe_size = 2;
        uac_alt_param->bit_resolution = 16;
        uac_alt_param->sample_freq_type = 0;
        uac_alt_param->sample_freq_lower = 8000;
        uac_alt_param->sample_freq_upper = 96000;
    } else {
        uac_alt_param->channels = 2;
        uac_alt_param->subframe_size = 2;
        uac_alt_param->bit_resolution = 16;
        uac_alt_param->sample_freq_type = 1;
        uac_alt_param->sample_freq[0] = 48000;
    }
    return ESP_OK;
}

esp_err_t __wrap_uac_host_device_start(uac_host_device_handle_t uac_dev_handle,
                                       const uac_host_stream_config_t *stream_config)
{
    if (!s_mock.enabled) {
        return __real_uac_host_device_start(uac_dev_handle, stream_config);
    }
    mock_uac_handle_t *h = (mock_uac_handle_t *)uac_dev_handle;
    if (h == NULL || !h->in_use) {
        return ESP_ERR_INVALID_STATE;
    }
    h->started = true;
    return ESP_OK;
}

esp_err_t __wrap_uac_host_device_stop(uac_host_device_handle_t uac_dev_handle)
{
    if (!s_mock.enabled) {
        return __real_uac_host_device_stop(uac_dev_handle);
    }
    mock_uac_handle_t *h = (mock_uac_handle_t *)uac_dev_handle;
    if (h == NULL || !h->in_use) {
        return ESP_ERR_INVALID_STATE;
    }
    h->started = false;
    return ESP_OK;
}

esp_err_t __wrap_uac_host_device_read(uac_host_device_handle_t uac_dev_handle,
                                      uint8_t *data, uint32_t size,
                                      uint32_t *bytes_read, uint32_t timeout)
{
    if (!s_mock.enabled) {
        return __real_uac_host_device_read(uac_dev_handle, data, size, bytes_read, timeout);
    }
    (void)timeout;
    mock_uac_handle_t *h = (mock_uac_handle_t *)uac_dev_handle;
    if (h == NULL || !h->in_use || !h->started || bytes_read == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    *bytes_read = 0;
    if (s_mock.read_ret != ESP_OK) {
        return s_mock.read_ret;
    }
    s_mock.read_calls++;
    if (s_mock.read_zero_after_calls > 0 && s_mock.read_calls >= s_mock.read_zero_after_calls) {
        return ESP_OK;
    }
    uint32_t chunk = size;
    if (s_mock.read_chunk_bytes > 0 && chunk > s_mock.read_chunk_bytes) {
        chunk = s_mock.read_chunk_bytes;
    }
    for (uint32_t i = 0; i < chunk; i++) {
        data[i] = (uint8_t)((s_mock.read_total_bytes + i) & 0xFF);
    }
    s_mock.read_total_bytes += chunk;
    *bytes_read = chunk;
    return ESP_OK;
}

esp_err_t __wrap_uac_host_device_write(uac_host_device_handle_t uac_dev_handle,
                                       uint8_t *data, uint32_t size, uint32_t timeout)
{
    if (!s_mock.enabled) {
        return __real_uac_host_device_write(uac_dev_handle, data, size, timeout);
    }
    (void)data;
    (void)timeout;
    mock_uac_handle_t *h = (mock_uac_handle_t *)uac_dev_handle;
    if (h == NULL || !h->in_use || !h->started) {
        return ESP_ERR_INVALID_STATE;
    }
    if (size > h->buffer_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    s_mock.write_calls++;
    s_mock.write_total_bytes += size;
    if (s_mock.disconnect_on_write_call > 0 &&
        s_mock.write_calls == s_mock.disconnect_on_write_call &&
        h->cb != NULL) {
        h->cb(uac_dev_handle, UAC_HOST_DRIVER_EVENT_DISCONNECTED, h->cb_arg);
    }
    return ESP_OK;
}

esp_err_t __wrap_uac_host_device_set_volume(uac_host_device_handle_t uac_dev_handle, uint8_t volume)
{
    if (!s_mock.enabled) {
        return __real_uac_host_device_set_volume(uac_dev_handle, volume);
    }
    mock_uac_handle_t *h = (mock_uac_handle_t *)uac_dev_handle;
    if (h == NULL || !h->in_use) {
        return ESP_ERR_INVALID_STATE;
    }
    s_mock.set_vol_calls++;
    s_mock.last_vol = volume;
    return s_mock.set_vol_ret;
}

esp_err_t __wrap_uac_host_device_set_mute(uac_host_device_handle_t uac_dev_handle, bool mute)
{
    if (!s_mock.enabled) {
        return __real_uac_host_device_set_mute(uac_dev_handle, mute);
    }
    mock_uac_handle_t *h = (mock_uac_handle_t *)uac_dev_handle;
    if (h == NULL || !h->in_use) {
        return ESP_ERR_INVALID_STATE;
    }
    s_mock.set_mute_calls++;
    s_mock.last_mute = mute;
    return s_mock.set_mute_ret;
}
