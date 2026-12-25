/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "usb/uac_host.h"

#ifdef __cplusplus
extern "C" {
#endif  /* __cplusplus */

typedef struct {
    bool                        in_use;
    bool                        started;
    uint8_t                     addr;
    uint8_t                     iface_num;
    uint32_t                    buffer_size;
    uac_host_device_event_cb_t  cb;
    void                       *cb_arg;
} mock_uac_handle_t;

typedef struct {
    bool                        enabled;
    bool                        installed;
    uac_host_driver_event_cb_t  drv_cb;
    void                       *drv_arg;
    mock_uac_handle_t           handles[2];
    int                         open_count;
    int                         close_count;
    int                         read_calls;
    uint32_t                    read_total_bytes;
    uint32_t                    read_chunk_bytes;
    int                         read_zero_after_calls;
    esp_err_t                   read_ret;
    int                         write_calls;
    uint32_t                    write_total_bytes;
    int                         disconnect_on_write_call;
    bool                        many_alts;
    int                         set_vol_calls;
    int                         set_mute_calls;
    uint8_t                     last_vol;
    bool                        last_mute;
    esp_err_t                   set_vol_ret;
    esp_err_t                   set_mute_ret;
    esp_err_t                   close_ret;
} mock_uac_host_state_t;

mock_uac_host_state_t *mock_uac_host_state(void);
void mock_uac_host_reset(bool enable);

#ifdef __cplusplus
}
#endif  /* __cplusplus */
