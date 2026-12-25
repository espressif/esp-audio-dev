/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO., LTD
 * SPDX-License-Identifier: LicenseRef-Espressif-Modified-MIT
 *
 * See LICENSE file for details.
 */

#include <string.h>
#include <stdlib.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#include "esp_cpu.h"
#include "esp_check.h"
#include "esp_log.h"

#include "usb/uac_host.h"
#include "audio_codec_uac_priv.h"

#define UAC_DEFAULT_CONNECT_TIMEOUT_MS  (5000)
#define UAC_DEFAULT_BUFFER_SIZE         (16 * 1024)
#define UAC_DEFAULT_BUFFER_THRESHOLD    (4 * 1024)
#define UAC_DEFAULT_RW_TIMEOUT_MS       (1000)
#define UAC_CAPS_MAX                    (32)
#define UAC_RESOLVE_POLL_MS             (20)
#define UAC_DEFAULT_MUTEX_TIMEOUT_MS    (1000)

#ifdef CONFIG_CODEC_UAC_MAX_DEVICES
#define UAC_MAX_DEVICES  CONFIG_CODEC_UAC_MAX_DEVICES
#else
#define UAC_MAX_DEVICES  (2)
#endif  /* CONFIG_CODEC_UAC_MAX_DEVICES */

typedef enum {
    UAC_ROLE_RX = 0,
    UAC_ROLE_TX,
    UAC_ROLE_MAX,
} codec_uac_role_t;

typedef struct {
    uac_host_device_handle_t  handle;
    bool                      started;
    bool                      closing;
    bool                      stop_on_close;
    int                       in_flight;
} uac_open_handle_t;

typedef struct {
    uint8_t                     addr;
    uint8_t                     iface_num;
    bool                        connected;
    bool                        opened;
    bool                        started;
    bool                        caps_cached;
    uint32_t                    generation;
    uac_open_handle_t          *h_ref;
    uac_binding_t              *owner;
    uac_host_dev_alt_param_t    selected_alt;
    esp_codec_dev_capability_t  caps[UAC_CAPS_MAX];
    uac_host_dev_alt_param_t    cap_alt[UAC_CAPS_MAX];
    uint8_t                     cap_alt_setting[UAC_CAPS_MAX];
    int                         cap_count;
} codec_uac_role_state_t;

typedef struct {
    bool                    in_use;
    uint8_t                 addr;
    codec_uac_role_state_t  role[UAC_ROLE_MAX];
} uac_device_t;

typedef struct {
    int                         refs;
    bool                        installed;
    uint8_t                     max_devices;
    uint32_t                    next_generation;
    SemaphoreHandle_t           lock;
    esp_codec_dev_uac_cfg_t     cfg;
    uac_device_t                devices[UAC_MAX_DEVICES];
    void                       *host_event_ctx;
    audio_codec_uac_event_cb_t  host_event_cb;
} codec_uac_ctx_t;

static const char *TAG = "CODEC_UAC_HOST";

static const uint32_t s_common_sample_rates[] = {
    8000, 11025, 12000, 16000, 22050, 24000,
    32000, 44100, 48000, 64000, 88200, 96000,
};

static codec_uac_ctx_t s_uac;

static inline bool lock_ctx(void)
{
    if (s_uac.lock == NULL) {
        return false;
    }
    if (xSemaphoreTake(s_uac.lock, pdMS_TO_TICKS(UAC_DEFAULT_MUTEX_TIMEOUT_MS)) == pdPASS) {
        return true;
    }
    ESP_LOGE(TAG, "Lock UAC context mutex timeout");
    return false;
}

static inline bool lock_ctx_forever(void)
{
    if (s_uac.lock == NULL) {
        return false;
    }
    xSemaphoreTake(s_uac.lock, portMAX_DELAY);
    return true;
}

static inline void unlock_ctx(void)
{
    if (s_uac.lock) {
        xSemaphoreGive(s_uac.lock);
    }
}

static inline void clear_role_caps(codec_uac_role_state_t *st)
{
    st->caps_cached = false;
    st->cap_count = 0;
    memset(st->caps, 0, sizeof(st->caps));
    memset(st->cap_alt, 0, sizeof(st->cap_alt));
    memset(st->cap_alt_setting, 0, sizeof(st->cap_alt_setting));
}

static esp_err_t ensure_ctx(void)
{
    if (s_uac.lock != NULL) {
        return ESP_OK;
    }
    if (s_uac.max_devices <= 0 || s_uac.max_devices > UAC_MAX_DEVICES) {
        s_uac.max_devices = UAC_MAX_DEVICES;
    }
    SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
    if (mutex == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (esp_cpu_compare_and_set((volatile uint32_t *)&s_uac.lock,
                                (uint32_t)NULL,
                                (uint32_t)mutex)) {
        return ESP_OK;
    }
    vSemaphoreDelete(mutex);
    return ESP_OK;
}

static int find_device_by_addr_locked(uint8_t addr)
{
    for (int i = 0; i < s_uac.max_devices; i++) {
        if (s_uac.devices[i].in_use && s_uac.devices[i].addr == addr) {
            return i;
        }
    }
    return -1;
}

static int alloc_device_locked(uint8_t addr)
{
    for (int i = 0; i < s_uac.max_devices; i++) {
        if (!s_uac.devices[i].in_use) {
            uac_device_t *dev = &s_uac.devices[i];
            memset(dev, 0, sizeof(*dev));
            dev->in_use = true;
            dev->addr = addr;
            return i;
        }
    }
    return -1;
}

static bool device_has_roles_locked(const uac_device_t *dev, esp_codec_dev_type_t dev_type)
{
    bool ok = true;
    if (dev_type & ESP_CODEC_DEV_TYPE_IN) {
        ok = ok && dev->role[UAC_ROLE_RX].connected;
    }
    if (dev_type & ESP_CODEC_DEV_TYPE_OUT) {
        ok = ok && dev->role[UAC_ROLE_TX].connected;
    }
    return ok;
}

static bool device_roles_available_locked(const uac_device_t *dev, const uac_binding_t *b,
                                          esp_codec_dev_type_t dev_type)
{
    if (!device_has_roles_locked(dev, dev_type)) {
        return false;
    }
    if ((dev_type & ESP_CODEC_DEV_TYPE_IN) &&
        dev->role[UAC_ROLE_RX].owner != NULL && dev->role[UAC_ROLE_RX].owner != b) {
        return false;
    }
    if ((dev_type & ESP_CODEC_DEV_TYPE_OUT) &&
        dev->role[UAC_ROLE_TX].owner != NULL && dev->role[UAC_ROLE_TX].owner != b) {
        return false;
    }
    return true;
}

static void free_device_if_idle_locked(uac_device_t *dev)
{
    for (int r = 0; r < UAC_ROLE_MAX; r++) {
        if (dev->role[r].connected || dev->role[r].h_ref != NULL) {
            return;
        }
    }
    memset(dev, 0, sizeof(*dev));
}

static esp_codec_dev_type_t device_connected_type_locked(const uac_device_t *dev)
{
    esp_codec_dev_type_t dev_type = ESP_CODEC_DEV_TYPE_NONE;
    if (dev->role[UAC_ROLE_RX].connected) {
        dev_type |= ESP_CODEC_DEV_TYPE_IN;
    }
    if (dev->role[UAC_ROLE_TX].connected) {
        dev_type |= ESP_CODEC_DEV_TYPE_OUT;
    }
    return dev_type;
}

static bool device_is_connected_locked(const uac_device_t *dev)
{
    return device_connected_type_locked(dev) != ESP_CODEC_DEV_TYPE_NONE;
}

static void dispatch_uac_event(esp_codec_dev_uac_event_type_t event, uint8_t addr,
                               esp_codec_dev_type_t dev_type)
{
    esp_codec_dev_uac_event_info_t info = {
        .event = event,
        .addr = addr,
        .dev_type = dev_type,
    };
    audio_codec_uac_event_cb_t host_cb = NULL;
    void *host_ctx = NULL;
    esp_codec_dev_uac_event_cb_t app_cb = NULL;
    void *app_ctx = NULL;

    if (lock_ctx()) {
        host_cb = s_uac.host_event_cb;
        host_ctx = s_uac.host_event_ctx;
        app_cb = s_uac.cfg.event_cb;
        app_ctx = s_uac.cfg.event_ctx;
        unlock_ctx();
    }

    if (host_cb != NULL) {
        host_cb(&info, host_ctx);
    }
    if (app_cb != NULL) {
        app_cb(&info, app_ctx);
    }
}

static void clear_role_state_locked(codec_uac_role_state_t *st)
{
    if (st->owner != NULL) {
        st->owner->resolved = false;
        st->owner->resolved_addr = 0;
        st->owner = NULL;
    }
    st->connected = false;
    st->opened = false;
    st->started = false;
    st->h_ref = NULL;
    st->generation = ++s_uac.next_generation;
    memset(&st->selected_alt, 0, sizeof(st->selected_alt));
    clear_role_caps(st);
}

static bool disconnect_device_locked(uac_device_t *dev)
{
    if (!device_is_connected_locked(dev)) {
        return false;
    }
    for (int r = 0; r < UAC_ROLE_MAX; r++) {
        clear_role_state_locked(&dev->role[r]);
    }
    free_device_if_idle_locked(dev);
    return true;
}

static uac_open_handle_t *acquire_active_handle_locked(const uac_binding_t *b, codec_uac_role_t role)
{
    if (b == NULL || !b->resolved) {
        return NULL;
    }
    int slot = find_device_by_addr_locked(b->resolved_addr);
    if (slot < 0) {
        return NULL;
    }
    codec_uac_role_state_t *st = &s_uac.devices[slot].role[role];
    if (!st->connected || !st->opened || !st->started) {
        return NULL;
    }
    if (st->owner != NULL && st->owner != b) {
        return NULL;
    }
    if (st->h_ref == NULL || __atomic_load_n(&st->h_ref->closing, __ATOMIC_ACQUIRE)) {
        return NULL;
    }
    st->h_ref->in_flight++;
    return st->h_ref;
}

static bool detach_handle_ref_locked(uac_open_handle_t *href, bool check_only)
{
    for (int i = 0; i < s_uac.max_devices; i++) {
        uac_device_t *dev = &s_uac.devices[i];
        if (!dev->in_use) {
            continue;
        }
        for (int r = 0; r < UAC_ROLE_MAX; r++) {
            if (dev->role[r].h_ref == href) {
                if (!check_only) {
                    dev->role[r].h_ref = NULL;
                    free_device_if_idle_locked(dev);
                }
                return true;
            }
        }
    }
    return false;
}

static esp_err_t close_handle_ref_core(uac_open_handle_t *href, bool dec_in_flight,
                                       bool set_closing, bool stop_on_close)
{
    if (href == NULL) {
        return ESP_OK;
    }
    bool do_close = false;
    bool do_stop = false;
    bool free_href = false;
    uac_host_device_handle_t raw = NULL;

    if (!lock_ctx_forever()) {
        return ESP_ERR_INVALID_STATE;
    }
    if (dec_in_flight && href->in_flight > 0) {
        href->in_flight--;
    }
    if (set_closing && !__atomic_load_n(&href->closing, __ATOMIC_ACQUIRE)) {
        href->stop_on_close = stop_on_close;
        __atomic_store_n(&href->closing, true, __ATOMIC_RELEASE);
    }
    if (__atomic_load_n(&href->closing, __ATOMIC_ACQUIRE) && href->in_flight == 0) {
        raw = href->handle;
        do_stop = href->stop_on_close;
        do_close = (raw != NULL);
        href->handle = NULL;
        href->stop_on_close = false;
    }
    unlock_ctx();

    if (!do_close) {
        return ESP_OK;
    }
    if (do_stop) {
        uac_host_device_stop(raw);
    }
    esp_err_t ret = uac_host_device_close(raw);
    if (lock_ctx_forever()) {
        if (ret == ESP_OK || ret == ESP_ERR_INVALID_ARG || ret == ESP_ERR_NOT_FOUND ||
            !detach_handle_ref_locked(href, true)) {
            detach_handle_ref_locked(href, false);
            free_href = true;
        } else {
            href->handle = raw;
        }
        unlock_ctx();
    }
    if (free_href) {
        free(href);
    }
    return ret;
}

static esp_err_t finish_close_handle_ref(uac_open_handle_t *href, bool set_closing, bool stop_on_close)
{
    return close_handle_ref_core(href, false, set_closing, stop_on_close);
}

static void release_active_handle(uac_open_handle_t *href)
{
    (void)close_handle_ref_core(href, true, false, false);
}

static bool update_role_connected_locked(uac_device_t *dev, codec_uac_role_t role,
                                         uint8_t addr, uint8_t iface_num, bool connected,
                                         esp_codec_dev_uac_event_type_t *out_event,
                                         uint8_t *out_addr, esp_codec_dev_type_t *out_dev_type)
{
    codec_uac_role_state_t *st = &dev->role[role];
    bool was_connected = device_is_connected_locked(dev);
    esp_codec_dev_type_t prev_type = device_connected_type_locked(dev);

    if (connected) {
        if (!st->started) {
            clear_role_caps(st);
        }
        st->addr = addr;
        st->iface_num = iface_num;
        st->connected = true;
        st->generation = ++s_uac.next_generation;
        if (!was_connected) {
            *out_event = ESP_CODEC_DEV_UAC_EVENT_CONNECTED;
            *out_addr = addr;
            *out_dev_type = device_connected_type_locked(dev);
            return true;
        }
        return false;
    }

    if (!st->connected && st->h_ref == NULL) {
        return false;
    }

    clear_role_state_locked(st);
    free_device_if_idle_locked(dev);
    if (was_connected && !device_is_connected_locked(dev)) {
        *out_event = ESP_CODEC_DEV_UAC_EVENT_DISCONNECTED;
        *out_addr = addr;
        *out_dev_type = prev_type;
        return true;
    }
    return false;
}

static void driver_event_cb(uint8_t addr, uint8_t iface_num, const uac_host_driver_event_t event, void *arg)
{
    (void)arg;
    codec_uac_role_t role;
    if (event == UAC_HOST_DRIVER_EVENT_RX_CONNECTED) {
        role = UAC_ROLE_RX;
    } else if (event == UAC_HOST_DRIVER_EVENT_TX_CONNECTED) {
        role = UAC_ROLE_TX;
    } else {
        return;
    }

    if (!lock_ctx()) {
        return;
    }
    int slot = find_device_by_addr_locked(addr);
    if (slot < 0) {
        slot = alloc_device_locked(addr);
    }
    if (slot < 0) {
        unlock_ctx();
        ESP_LOGW(TAG, "No free slot for UAC device addr %u (max %d)", (unsigned)addr, s_uac.max_devices);
        return;
    }
    uac_device_t *dev = &s_uac.devices[slot];
    uint8_t out_addr = addr;
    esp_codec_dev_uac_event_type_t out_event = ESP_CODEC_DEV_UAC_EVENT_CONNECTED;
    esp_codec_dev_type_t out_dev_type = ESP_CODEC_DEV_TYPE_NONE;
    bool notify = update_role_connected_locked(dev, role, addr, iface_num, true,
                                               &out_event, &out_addr, &out_dev_type);
    unlock_ctx();
    ESP_LOGI(TAG, "UAC %s connected, addr %u iface %u (slot %d)", role == UAC_ROLE_RX ? "RX" : "TX", (unsigned)addr, (unsigned)iface_num, slot);
    if (notify) {
        dispatch_uac_event(out_event, out_addr, out_dev_type);
    }
}

static void device_event_cb(uac_host_device_handle_t handle, const uac_host_device_event_t event, void *arg)
{
    (void)arg;
    if (event == UAC_HOST_DEVICE_EVENT_TRANSFER_ERROR) {
        ESP_LOGW(TAG, "UAC transfer error on handle %p", handle);
        return;
    }
    if (event != UAC_HOST_DRIVER_EVENT_DISCONNECTED) {
        return;
    }
    uac_open_handle_t *close_refs[UAC_ROLE_MAX] = {NULL};
    bool matched = false;
    uint8_t out_addr = 0;
    esp_codec_dev_type_t out_dev_type = ESP_CODEC_DEV_TYPE_NONE;
    bool notify_disconnect = false;

    if (!lock_ctx()) {
        return;
    }
    for (int i = 0; i < s_uac.max_devices; i++) {
        uac_device_t *dev = &s_uac.devices[i];
        if (!dev->in_use) {
            continue;
        }
        for (int r = 0; r < UAC_ROLE_MAX; r++) {
            if (dev->role[r].h_ref == NULL || dev->role[r].h_ref->handle != handle) {
                continue;
            }
            matched = true;
            out_addr = dev->addr;
            out_dev_type = device_connected_type_locked(dev);
            for (int k = 0; k < UAC_ROLE_MAX; k++) {
                if (dev->role[k].h_ref != NULL && dev->role[k].h_ref->handle != NULL) {
                    close_refs[k] = dev->role[k].h_ref;
                    close_refs[k]->stop_on_close = false;
                    __atomic_store_n(&close_refs[k]->closing, true, __ATOMIC_RELEASE);
                }
            }
            notify_disconnect = disconnect_device_locked(dev);
            break;
        }
        if (matched) {
            break;
        }
    }
    unlock_ctx();

    for (int k = 0; k < UAC_ROLE_MAX; k++) {
        if (close_refs[k] != NULL) {
            finish_close_handle_ref(close_refs[k], false, false);
        }
    }
    if (notify_disconnect) {
        dispatch_uac_event(ESP_CODEC_DEV_UAC_EVENT_DISCONNECTED, out_addr, out_dev_type);
    }
}

static esp_err_t ensure_driver_installed(void)
{
    esp_err_t ret = ensure_ctx();
    if (ret != ESP_OK) {
        return ret;
    }
    if (!lock_ctx()) {
        return ESP_ERR_TIMEOUT;
    }
    if (s_uac.installed) {
        unlock_ctx();
        return ESP_OK;
    }
    unlock_ctx();

    uac_host_driver_config_t cfg = {
        .create_background_task = true,
        .task_priority = CONFIG_CODEC_UAC_DRV_PRIORITY,
        .stack_size = CONFIG_CODEC_UAC_DRV_STACK_SIZE,
#if CONFIG_FREERTOS_UNICORE
        .core_id = 0,
#else
        .core_id = CONFIG_CODEC_UAC_DRV_CORE_ID,
#endif  /* CONFIG_FREERTOS_UNICORE */
        .callback = driver_event_cb,
        .callback_arg = NULL,
    };
    ret = uac_host_install(&cfg);
    ESP_RETURN_ON_ERROR(ret, TAG, "Install UAC host driver failed");

    if (!lock_ctx()) {
        uac_host_uninstall();
        return ESP_ERR_TIMEOUT;
    }
    s_uac.installed = true;
    unlock_ctx();
    return ESP_OK;
}

static uint8_t requested_channels(const esp_codec_dev_sample_info_t *fs)
{
    if (fs->channel_mask) {
        uint16_t mask = fs->channel_mask;
        uint8_t count = 0;
        while (mask) {
            count += mask & 1;
            mask >>= 1;
        }
        return count;
    }
    return fs->channel;
}

static bool sample_freq_matches(const uac_host_dev_alt_param_t *alt, uint32_t rate)
{
    if (alt->sample_freq_type == 0) {
        return rate >= alt->sample_freq_lower && rate <= alt->sample_freq_upper;
    }
    uint8_t freq_num = alt->sample_freq_type;
    if (freq_num > UAC_FREQ_NUM_MAX) {
        freq_num = UAC_FREQ_NUM_MAX;
    }
    for (int i = 0; i < freq_num; i++) {
        if (alt->sample_freq[i] == rate) {
            return true;
        }
    }
    return false;
}

static bool cap_equals(const esp_codec_dev_capability_t *a, const esp_codec_dev_capability_t *b)
{
    return a->dev_type == b->dev_type &&
           a->mode == b->mode &&
           a->fixed.channel == b->fixed.channel &&
           a->fixed.bits_per_sample == b->fixed.bits_per_sample &&
           a->fixed.sample_rate == b->fixed.sample_rate;
}

static int copy_caps_to_user(const codec_uac_role_state_t *st, esp_codec_dev_type_t dev_type,
                             esp_codec_dev_capability_t *caps, int *count)
{
    int required = st->cap_count;
    if (caps == NULL || *count == 0) {
        *count = required;
        return ESP_CODEC_DEV_OK;
    }
    if (*count < required) {
        *count = required;
        return ESP_CODEC_DEV_NO_MEM;
    }
    for (int i = 0; i < required; i++) {
        caps[i] = st->caps[i];
        caps[i].dev_type = dev_type;
    }
    *count = required;
    return ESP_CODEC_DEV_OK;
}

static bool add_fixed_cap(codec_uac_role_state_t *st, const uac_host_dev_alt_param_t *alt,
                          uint8_t alt_setting, uint32_t sample_rate)
{
    esp_codec_dev_capability_t cap = {
        .name = "UAC",
        .mode = ESP_CODEC_DEV_CAPS_MODE_FIXED,
        .fixed = {
            .channel = alt->channels,
            .bits_per_sample = alt->bit_resolution,
            .sample_rate = sample_rate,
        },
    };
    for (int i = 0; i < st->cap_count; i++) {
        if (cap_equals(&st->caps[i], &cap)) {
            return true;
        }
    }
    if (st->cap_count >= UAC_CAPS_MAX) {
        ESP_LOGW(TAG, "UAC capability table full (%d), truncating", UAC_CAPS_MAX);
        return false;
    }
    st->caps[st->cap_count] = cap;
    st->cap_alt[st->cap_count] = *alt;
    st->cap_alt_setting[st->cap_count] = alt_setting;
    st->cap_count++;
    return true;
}

static esp_err_t build_caps_from_handle(codec_uac_role_state_t *st, uac_host_device_handle_t handle,
                                        const uac_open_handle_t *href)
{
    if (href != NULL && __atomic_load_n(&href->closing, __ATOMIC_ACQUIRE)) {
        return ESP_ERR_INVALID_STATE;
    }
    uac_host_dev_info_t info = {0};
    esp_err_t ret = uac_host_get_device_info(handle, &info);
    if (ret != ESP_OK) {
        return ret;
    }
    clear_role_caps(st);
    bool full = false;
    for (uint8_t alt_num = 1; alt_num <= info.iface_alt_num && !full; alt_num++) {
        if (href != NULL && __atomic_load_n(&href->closing, __ATOMIC_ACQUIRE)) {
            return ESP_ERR_INVALID_STATE;
        }
        uac_host_dev_alt_param_t alt = {0};
        ret = uac_host_get_device_alt_param(handle, alt_num, &alt);
        if (ret != ESP_OK) {
            continue;
        }
        if (alt.sample_freq_type == 0) {
            for (int i = 0; i < (int)(sizeof(s_common_sample_rates) / sizeof(s_common_sample_rates[0])); i++) {
                uint32_t rate = s_common_sample_rates[i];
                if (rate >= alt.sample_freq_lower && rate <= alt.sample_freq_upper) {
                    if (!add_fixed_cap(st, &alt, alt_num, rate)) {
                        full = true;
                        break;
                    }
                }
            }
        } else {
            uint8_t freq_num = alt.sample_freq_type;
            if (freq_num > UAC_FREQ_NUM_MAX) {
                freq_num = UAC_FREQ_NUM_MAX;
            }
            for (int i = 0; i < freq_num; i++) {
                if (!add_fixed_cap(st, &alt, alt_num, alt.sample_freq[i])) {
                    full = true;
                    break;
                }
            }
        }
    }
    st->caps_cached = st->cap_count > 0;
    return st->cap_count > 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}

static esp_err_t select_alt(uac_host_device_handle_t handle,
                            const uac_host_dev_info_t *info,
                            const esp_codec_dev_sample_info_t *fs,
                            uac_host_dev_alt_param_t *selected)
{
    uint8_t channels = requested_channels(fs);
    for (uint8_t alt_num = 1; alt_num <= info->iface_alt_num; alt_num++) {
        uac_host_dev_alt_param_t alt = {0};
        esp_err_t ret = uac_host_get_device_alt_param(handle, alt_num, &alt);
        if (ret != ESP_OK) {
            continue;
        }
        if (alt.channels == channels &&
            alt.bit_resolution == fs->bits_per_sample &&
            sample_freq_matches(&alt, fs->sample_rate)) {
            *selected = alt;
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t select_alt_from_cache(const codec_uac_role_state_t *st,
                                       const esp_codec_dev_sample_info_t *fs,
                                       uac_host_dev_alt_param_t *selected)
{
    uint8_t channels = requested_channels(fs);
    for (int i = 0; i < st->cap_count; i++) {
        const esp_codec_dev_capability_t *cap = &st->caps[i];
        if (cap->mode == ESP_CODEC_DEV_CAPS_MODE_FIXED &&
            cap->fixed.channel == channels &&
            cap->fixed.bits_per_sample == fs->bits_per_sample &&
            cap->fixed.sample_rate == fs->sample_rate) {
            *selected = st->cap_alt[i];
            return ESP_OK;
        }
    }
    return ESP_ERR_NOT_SUPPORTED;
}

static inline uint32_t size_per_second(const uac_host_dev_alt_param_t *alt, uint32_t sample_rate)
{
    uint32_t bytes_per_sample = alt->subframe_size ? alt->subframe_size : (alt->bit_resolution / 8);
    return sample_rate * alt->channels * bytes_per_sample;
}

static inline uint32_t cfg_buffer_size(void)
{
    return s_uac.cfg.host_buffer_size ? s_uac.cfg.host_buffer_size : UAC_DEFAULT_BUFFER_SIZE;
}

static uint32_t cfg_threshold(void)
{
    uint32_t buffer_size = cfg_buffer_size();
    uint32_t threshold = s_uac.cfg.buffer_threshold ? s_uac.cfg.buffer_threshold : UAC_DEFAULT_BUFFER_THRESHOLD;
    if (threshold > buffer_size) {
        threshold = buffer_size / 2;
    }
    return threshold;
}

static uint32_t cfg_timeout_ms(void)
{
    return s_uac.cfg.connect_timeout_ms ? s_uac.cfg.connect_timeout_ms : UAC_DEFAULT_CONNECT_TIMEOUT_MS;
}

static int resolve_slot_locked(uac_binding_t *b, esp_codec_dev_type_t dev_type)
{
    if (b->resolved) {
        int s = find_device_by_addr_locked(b->resolved_addr);
        if (s >= 0 && device_roles_available_locked(&s_uac.devices[s], b, dev_type)) {
            if (b->dev_type & ESP_CODEC_DEV_TYPE_IN) {
                s_uac.devices[s].role[UAC_ROLE_RX].owner = b;
            }
            if (b->dev_type & ESP_CODEC_DEV_TYPE_OUT) {
                s_uac.devices[s].role[UAC_ROLE_TX].owner = b;
            }
            return s;
        }
        return -1;
    }

    int picked = -1;
    switch (b->mode) {
        case ESP_CODEC_DEV_UAC_SELECT_BY_ADDR: {
            int s = find_device_by_addr_locked(b->sel_addr);
            if (s >= 0 && device_roles_available_locked(&s_uac.devices[s], b, dev_type)) {
                picked = s;
            }
            break;
        }
        case ESP_CODEC_DEV_UAC_SELECT_FIRST:
        default:
            for (int i = 0; i < s_uac.max_devices; i++) {
                if (s_uac.devices[i].in_use &&
                    device_roles_available_locked(&s_uac.devices[i], b, dev_type)) {
                    picked = i;
                    break;
                }
            }
            break;
    }

    if (picked >= 0) {
        b->resolved = true;
        b->resolved_addr = s_uac.devices[picked].addr;
        if (b->dev_type & ESP_CODEC_DEV_TYPE_IN) {
            s_uac.devices[picked].role[UAC_ROLE_RX].owner = b;
        }
        if (b->dev_type & ESP_CODEC_DEV_TYPE_OUT) {
            s_uac.devices[picked].role[UAC_ROLE_TX].owner = b;
        }
    }
    return picked;
}

static int wait_and_resolve(uac_binding_t *b, esp_codec_dev_type_t dev_type, uint8_t *out_addr)
{
    TickType_t start = xTaskGetTickCount();
    for (;;) {
        if (!lock_ctx()) {
            vTaskDelay(pdMS_TO_TICKS(UAC_RESOLVE_POLL_MS));
            continue;
        }
        int slot = resolve_slot_locked(b, dev_type);
        if (slot >= 0 && out_addr != NULL) {
            *out_addr = s_uac.devices[slot].addr;
        }
        unlock_ctx();
        if (slot >= 0) {
            return slot;
        }
        if ((xTaskGetTickCount() - start) >= pdMS_TO_TICKS(cfg_timeout_ms())) {
            return -1;
        }
        vTaskDelay(pdMS_TO_TICKS(UAC_RESOLVE_POLL_MS));
    }
}

static esp_err_t open_and_start(uac_binding_t *b, uint8_t addr, codec_uac_role_t role,
                                const esp_codec_dev_sample_info_t *req_fs)
{
    codec_uac_role_state_t snapshot = {0};
    if (!lock_ctx()) {
        return ESP_ERR_TIMEOUT;
    }
    int slot = find_device_by_addr_locked(addr);
    if (slot < 0) {
        unlock_ctx();
        return ESP_ERR_INVALID_STATE;
    }
    uac_device_t *dev = &s_uac.devices[slot];
    if (dev->role[role].owner != NULL && dev->role[role].owner != b) {
        unlock_ctx();
        return ESP_ERR_INVALID_STATE;
    }
    snapshot = dev->role[role];
    uint32_t expected_gen = snapshot.generation;
    unlock_ctx();

    if (snapshot.started && snapshot.h_ref != NULL) {
        return ESP_OK;
    }
    if (snapshot.h_ref != NULL || !snapshot.connected) {
        return ESP_ERR_INVALID_STATE;
    }
    if (req_fs->sample_rate == 0 || req_fs->bits_per_sample == 0 ||
        requested_channels(req_fs) == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    uac_host_device_config_t dev_cfg = {
        .addr = snapshot.addr,
        .iface_num = snapshot.iface_num,
        .buffer_size = cfg_buffer_size(),
        .buffer_threshold = cfg_threshold(),
        .callback = device_event_cb,
        .callback_arg = (void *)(intptr_t)role,
    };
    uac_host_device_handle_t handle = NULL;
    esp_err_t ret = uac_host_device_open(&dev_cfg, &handle);
    if (ret != ESP_OK) {
        if (lock_ctx()) {
            int cur_slot = find_device_by_addr_locked(addr);
            if (cur_slot >= 0 && s_uac.devices[cur_slot].role[role].generation == expected_gen) {
                clear_role_caps(&s_uac.devices[cur_slot].role[role]);
            }
            unlock_ctx();
        }
        ESP_LOGE(TAG, "Open UAC device failed");
        return ret;
    }

    uac_host_dev_info_t info = {0};
    if (snapshot.caps_cached) {
        ret = select_alt_from_cache(&snapshot, req_fs, &snapshot.selected_alt);
    } else {
        ret = build_caps_from_handle(&snapshot, handle, NULL);
        if (ret == ESP_OK) {
            ret = select_alt_from_cache(&snapshot, req_fs, &snapshot.selected_alt);
        }
    }
    if (ret != ESP_OK) {
        esp_err_t info_ret = uac_host_get_device_info(handle, &info);
        if (info_ret == ESP_OK) {
            ret = select_alt(handle, &info, req_fs, &snapshot.selected_alt);
        }
    }
    if (ret != ESP_OK) {
        uac_host_device_close(handle);
        return ret;
    }

    uac_host_stream_config_t stream_cfg = {
        .channels = snapshot.selected_alt.channels,
        .bit_resolution = snapshot.selected_alt.bit_resolution,
        .sample_freq = req_fs->sample_rate,
        .flags = 0,
    };
    ret = uac_host_device_start(handle, &stream_cfg);
    if (ret != ESP_OK) {
        uac_host_device_close(handle);
        return ret;
    }

    uac_open_handle_t *href = (uac_open_handle_t *)calloc(1, sizeof(uac_open_handle_t));
    if (href == NULL) {
        uac_host_device_stop(handle);
        uac_host_device_close(handle);
        return ESP_ERR_NO_MEM;
    }
    href->handle = handle;
    href->started = true;

    if (!lock_ctx()) {
        uac_host_device_stop(handle);
        uac_host_device_close(handle);
        free(href);
        return ESP_ERR_TIMEOUT;
    }
    slot = find_device_by_addr_locked(addr);
    if (slot < 0 || !s_uac.devices[slot].role[role].connected ||
        s_uac.devices[slot].role[role].generation != expected_gen ||
        (s_uac.devices[slot].role[role].owner != NULL && s_uac.devices[slot].role[role].owner != b) ||
        s_uac.devices[slot].role[role].h_ref != NULL) {
        unlock_ctx();
        uac_host_device_stop(handle);
        uac_host_device_close(handle);
        free(href);
        return ESP_ERR_INVALID_STATE;
    }
    codec_uac_role_state_t *st = &s_uac.devices[slot].role[role];
    st->h_ref = href;
    st->opened = true;
    st->started = true;
    st->owner = b;
    st->selected_alt = snapshot.selected_alt;
    if (snapshot.caps_cached) {
        st->caps_cached = true;
        st->cap_count = snapshot.cap_count;
        memcpy(st->caps, snapshot.caps, sizeof(st->caps));
        memcpy(st->cap_alt, snapshot.cap_alt, sizeof(st->cap_alt));
        memcpy(st->cap_alt_setting, snapshot.cap_alt_setting, sizeof(st->cap_alt_setting));
    }
    unlock_ctx();
    ESP_LOGI(TAG, "UAC %s started, addr %u, %u Hz, %u-bit, %u ch, %lu B/s",
             role == UAC_ROLE_RX ? "RX" : "TX", (unsigned)snapshot.addr,
             (unsigned)req_fs->sample_rate,
             (unsigned)snapshot.selected_alt.bit_resolution,
             (unsigned)snapshot.selected_alt.channels,
             (unsigned long)size_per_second(&snapshot.selected_alt, req_fs->sample_rate));
    return ESP_OK;
}

static esp_err_t close_role_by_addr(const uac_binding_t *b, uint8_t addr, codec_uac_role_t role, bool clear_owner)
{
    uac_open_handle_t *href = NULL;
    bool stop_on_close = false;
    if (!lock_ctx()) {
        return ESP_ERR_TIMEOUT;
    }
    int slot = find_device_by_addr_locked(addr);
    if (slot < 0) {
        unlock_ctx();
        return ESP_OK;
    }
    uac_device_t *dev = &s_uac.devices[slot];
    codec_uac_role_state_t *st = &dev->role[role];
    if (b != NULL && st->owner != NULL && st->owner != b) {
        unlock_ctx();
        return ESP_OK;
    }
    href = st->h_ref;
    stop_on_close = st->started;
    st->opened = false;
    st->started = false;
    if (clear_owner) {
        st->owner = NULL;
    }
    if (href != NULL) {
        if (!__atomic_load_n(&href->closing, __ATOMIC_ACQUIRE)) {
            href->stop_on_close = stop_on_close;
            __atomic_store_n(&href->closing, true, __ATOMIC_RELEASE);
        }
    } else {
        free_device_if_idle_locked(dev);
    }
    memset(&st->selected_alt, 0, sizeof(st->selected_alt));
    unlock_ctx();

    return finish_close_handle_ref(href, false, stop_on_close);
}

static esp_err_t close_role_slot(int slot, codec_uac_role_t role)
{
    uac_open_handle_t *href = NULL;
    bool stop_on_close = false;
    if (!lock_ctx()) {
        return ESP_ERR_TIMEOUT;
    }
    uac_device_t *dev = &s_uac.devices[slot];
    codec_uac_role_state_t *st = &dev->role[role];
    href = st->h_ref;
    stop_on_close = st->started;
    st->opened = false;
    st->started = false;
    st->owner = NULL;
    if (href != NULL) {
        if (!__atomic_load_n(&href->closing, __ATOMIC_ACQUIRE)) {
            href->stop_on_close = stop_on_close;
            __atomic_store_n(&href->closing, true, __ATOMIC_RELEASE);
        }
    } else {
        free_device_if_idle_locked(dev);
    }
    memset(&st->selected_alt, 0, sizeof(st->selected_alt));
    unlock_ctx();

    return finish_close_handle_ref(href, false, stop_on_close);
}

static int ensure_role_caps(uint8_t addr, codec_uac_role_t role)
{
    codec_uac_role_state_t snapshot = {0};
    uac_open_handle_t *href = NULL;
    if (!lock_ctx()) {
        return ESP_CODEC_DEV_TIMEOUT;
    }
    int slot = find_device_by_addr_locked(addr);
    if (slot < 0) {
        unlock_ctx();
        return ESP_CODEC_DEV_NOT_FOUND;
    }
    snapshot = s_uac.devices[slot].role[role];
    if (snapshot.h_ref != NULL && !__atomic_load_n(&snapshot.h_ref->closing, __ATOMIC_ACQUIRE)) {
        href = snapshot.h_ref;
        href->in_flight++;
    }
    uint32_t expected_gen = snapshot.generation;
    unlock_ctx();
    if (snapshot.caps_cached) {
        release_active_handle(href);
        return ESP_CODEC_DEV_OK;
    }
    if (!snapshot.connected) {
        release_active_handle(href);
        return ESP_CODEC_DEV_NOT_FOUND;
    }

    uac_host_device_handle_t handle = (href != NULL) ? href->handle : NULL;
    bool opened_temp = false;
    if (handle == NULL) {
        uac_host_device_config_t dev_cfg = {
            .addr = snapshot.addr,
            .iface_num = snapshot.iface_num,
            .buffer_size = cfg_buffer_size(),
            .buffer_threshold = cfg_threshold(),
            .callback = device_event_cb,
            .callback_arg = (void *)(intptr_t)role,
        };
        esp_err_t ret = uac_host_device_open(&dev_cfg, &handle);
        if (ret != ESP_OK) {
            if (lock_ctx()) {
                int cur_slot = find_device_by_addr_locked(addr);
                if (cur_slot >= 0 && s_uac.devices[cur_slot].role[role].generation == expected_gen) {
                    clear_role_caps(&s_uac.devices[cur_slot].role[role]);
                }
                unlock_ctx();
            }
            return esp_err_to_codec_err(ret);
        }
        opened_temp = true;
    }

    esp_err_t ret = build_caps_from_handle(&snapshot, handle, href);
    if (opened_temp) {
        uac_host_device_close(handle);
    }
    release_active_handle(href);
    if (ret != ESP_OK) {
        return esp_err_to_codec_err(ret);
    }

    if (!lock_ctx()) {
        return ESP_CODEC_DEV_TIMEOUT;
    }
    slot = find_device_by_addr_locked(addr);
    if (slot < 0 || !s_uac.devices[slot].role[role].connected ||
        s_uac.devices[slot].role[role].generation != expected_gen) {
        unlock_ctx();
        return ESP_CODEC_DEV_NOT_FOUND;
    }
    codec_uac_role_state_t *st = &s_uac.devices[slot].role[role];
    st->caps_cached = true;
    st->cap_count = snapshot.cap_count;
    memcpy(st->caps, snapshot.caps, sizeof(st->caps));
    memcpy(st->cap_alt, snapshot.cap_alt, sizeof(st->cap_alt));
    memcpy(st->cap_alt_setting, snapshot.cap_alt_setting, sizeof(st->cap_alt_setting));
    unlock_ctx();
    return ESP_CODEC_DEV_OK;
}

esp_err_t audio_codec_uac_get_dev_num(uint8_t *num)
{
    ESP_RETURN_ON_FALSE(num != NULL, ESP_ERR_INVALID_ARG, TAG, "num is NULL");
    *num = 0;
    if (!lock_ctx()) {
        return ESP_ERR_TIMEOUT;
    }
    for (int i = 0; i < s_uac.max_devices; i++) {
        if (s_uac.devices[i].in_use && device_is_connected_locked(&s_uac.devices[i])) {
            (*num)++;
        }
    }
    unlock_ctx();
    return ESP_OK;
}

esp_err_t audio_codec_uac_get_dev_info(uint8_t index, esp_codec_dev_uac_info_t *info)
{
    ESP_RETURN_ON_FALSE(info != NULL, ESP_ERR_INVALID_ARG, TAG, "info is NULL");
    if (!lock_ctx()) {
        return ESP_ERR_TIMEOUT;
    }
    uint8_t ordinal = 0;
    esp_err_t ret = ESP_ERR_NOT_FOUND;
    for (int i = 0; i < s_uac.max_devices; i++) {
        uac_device_t *dev = &s_uac.devices[i];
        if (!dev->in_use || !device_is_connected_locked(dev)) {
            continue;
        }
        if (ordinal == index) {
            info->addr = dev->addr;
            info->dev_type = device_connected_type_locked(dev);
            ret = ESP_OK;
            break;
        }
        ordinal++;
    }
    unlock_ctx();
    return ret;
}

esp_err_t audio_codec_uac_host_set_event_cb(audio_codec_uac_event_cb_t cb, void *ctx)
{
    if (!lock_ctx()) {
        return ESP_ERR_TIMEOUT;
    }
    s_uac.host_event_cb = cb;
    s_uac.host_event_ctx = ctx;
    unlock_ctx();
    return ESP_OK;
}

esp_err_t audio_codec_uac_host_init(const esp_codec_dev_uac_cfg_t *cfg)
{
    esp_err_t ret = ensure_ctx();
    if (ret != ESP_OK) {
        return ret;
    }
    if (!lock_ctx()) {
        return ESP_ERR_TIMEOUT;
    }
    s_uac.refs++;
    if (cfg) {
        s_uac.cfg = *cfg;
    } else {
        memset(&s_uac.cfg, 0, sizeof(s_uac.cfg));
    }
    if (s_uac.cfg.max_devices > 0 && s_uac.cfg.max_devices <= UAC_MAX_DEVICES) {
        s_uac.max_devices = s_uac.cfg.max_devices;
    } else {
        s_uac.max_devices = UAC_MAX_DEVICES;
    }
    unlock_ctx();

    ret = ensure_driver_installed();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "UAC driver install deferred until USB host is ready");
    }
    return ESP_OK;
}

esp_err_t audio_codec_uac_host_deinit(void)
{
    if (!lock_ctx()) {
        return ESP_ERR_TIMEOUT;
    }
    bool dec_ref = false;
    if (s_uac.refs > 0) {
        s_uac.refs--;
        dec_ref = true;
    }
    if (s_uac.refs > 0) {
        unlock_ctx();
        return ESP_OK;
    }
    int max_devices = s_uac.max_devices;
    unlock_ctx();

    esp_err_t close_err = ESP_OK;
    for (int i = 0; i < max_devices; i++) {
        for (int r = 0; r < UAC_ROLE_MAX; r++) {
            esp_err_t slot_ret = close_role_slot(i, (codec_uac_role_t)r);
            if (slot_ret != ESP_OK && close_err == ESP_OK) {
                close_err = slot_ret;
            }
        }
    }
    if (close_err != ESP_OK) {
        if (dec_ref && lock_ctx_forever()) {
            s_uac.refs++;
            unlock_ctx();
        }
        return close_err;
    }

    if (!lock_ctx_forever()) {
        return ESP_ERR_INVALID_STATE;
    }
    bool installed = s_uac.installed;
    s_uac.installed = false;
    unlock_ctx();
    if (installed) {
        esp_err_t ret = uac_host_uninstall();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Uninstall UAC host driver failed: %s", esp_err_to_name(ret));
            if (lock_ctx_forever()) {
                s_uac.installed = true;
                if (dec_ref) {
                    s_uac.refs++;
                }
                unlock_ctx();
            }
            return ret;
        }
    }

    if (lock_ctx_forever()) {
        s_uac.refs = 0;
        s_uac.max_devices = 0;
        memset(s_uac.devices, 0, sizeof(s_uac.devices));
        memset(&s_uac.cfg, 0, sizeof(s_uac.cfg));
        s_uac.host_event_cb = NULL;
        s_uac.host_event_ctx = NULL;
        unlock_ctx();
    }
    return ESP_OK;
}

void audio_codec_uac_unbind(uac_binding_t *b)
{
    if (b == NULL) {
        return;
    }
    if (!lock_ctx_forever()) {
        b->resolved = false;
        b->resolved_addr = 0;
        return;
    }
    for (int i = 0; i < s_uac.max_devices; i++) {
        if (!s_uac.devices[i].in_use) {
            continue;
        }
        for (int r = 0; r < UAC_ROLE_MAX; r++) {
            if (s_uac.devices[i].role[r].owner == b) {
                s_uac.devices[i].role[r].owner = NULL;
            }
        }
    }
    b->resolved = false;
    b->resolved_addr = 0;
    unlock_ctx();
}

esp_err_t audio_codec_uac_set_fmt(uac_binding_t *b, esp_codec_dev_type_t dev_type,
                                  const esp_codec_dev_sample_info_t *fs)
{
    (void)dev_type;
    ESP_RETURN_ON_FALSE(b != NULL && fs != NULL, ESP_CODEC_DEV_INVALID_ARG, TAG, "Invalid set_fmt args");
    b->req_fs = *fs;
    return ESP_CODEC_DEV_OK;
}

esp_err_t audio_codec_uac_enable(uac_binding_t *b, esp_codec_dev_type_t dev_type, bool enable)
{
    ESP_RETURN_ON_FALSE(b != NULL, ESP_CODEC_DEV_INVALID_ARG, TAG, "binding NULL");
    if (!enable) {
        if (!lock_ctx()) {
            return ESP_CODEC_DEV_TIMEOUT;
        }
        uint8_t addr = b->resolved_addr;
        bool resolved = b->resolved;
        unlock_ctx();
        if (resolved) {
            esp_err_t close_ret = ESP_OK;
            if (dev_type & ESP_CODEC_DEV_TYPE_IN) {
                esp_err_t rx_ret = close_role_by_addr(b, addr, UAC_ROLE_RX, false);
                if (rx_ret != ESP_OK && close_ret == ESP_OK) {
                    close_ret = rx_ret;
                }
            }
            if (dev_type & ESP_CODEC_DEV_TYPE_OUT) {
                esp_err_t tx_ret = close_role_by_addr(b, addr, UAC_ROLE_TX, false);
                if (tx_ret != ESP_OK && close_ret == ESP_OK) {
                    close_ret = tx_ret;
                }
            }
            if (close_ret != ESP_OK) {
                return esp_err_to_codec_err(close_ret);
            }
        }
        return ESP_CODEC_DEV_OK;
    }

    esp_err_t ret = ensure_driver_installed();
    if (ret != ESP_OK) {
        return esp_err_to_codec_err(ret);
    }
    uint8_t addr = 0;
    int slot = wait_and_resolve(b, dev_type, &addr);
    if (slot < 0) {
        return ESP_CODEC_DEV_NOT_FOUND;
    }
    if (dev_type & ESP_CODEC_DEV_TYPE_IN) {
        ret = open_and_start(b, addr, UAC_ROLE_RX, &b->req_fs);
        if (ret != ESP_OK) {
            return esp_err_to_codec_err(ret);
        }
    }
    if (dev_type & ESP_CODEC_DEV_TYPE_OUT) {
        ret = open_and_start(b, addr, UAC_ROLE_TX, &b->req_fs);
        if (ret != ESP_OK) {
            if (dev_type & ESP_CODEC_DEV_TYPE_IN) {
                close_role_by_addr(b, addr, UAC_ROLE_RX, false);
            }
            return esp_err_to_codec_err(ret);
        }
    }
    return ESP_CODEC_DEV_OK;
}

esp_err_t audio_codec_uac_get_caps(uac_binding_t *b, esp_codec_dev_type_t dev_type,
                                   esp_codec_dev_capability_t *caps, int *count)
{
    if (b == NULL || count == NULL || *count < 0 ||
        dev_type == ESP_CODEC_DEV_TYPE_NONE ||
        (dev_type & ~(ESP_CODEC_DEV_TYPE_IN_OUT)) != 0) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }

    esp_err_t ret = ensure_driver_installed();
    if (ret != ESP_OK) {
        return esp_err_to_codec_err(ret);
    }
    uint8_t addr = 0;
    int slot = wait_and_resolve(b, dev_type, &addr);
    if (slot < 0) {
        return ESP_CODEC_DEV_NOT_FOUND;
    }

    int cret = ESP_CODEC_DEV_OK;
    if (dev_type & ESP_CODEC_DEV_TYPE_IN) {
        cret = ensure_role_caps(addr, UAC_ROLE_RX);
        if (cret != ESP_CODEC_DEV_OK) {
            return cret;
        }
    }
    if (dev_type & ESP_CODEC_DEV_TYPE_OUT) {
        cret = ensure_role_caps(addr, UAC_ROLE_TX);
        if (cret != ESP_CODEC_DEV_OK) {
            return cret;
        }
    }

    codec_uac_role_state_t rx = {0};
    codec_uac_role_state_t tx = {0};
    if (!lock_ctx()) {
        return ESP_CODEC_DEV_TIMEOUT;
    }
    slot = find_device_by_addr_locked(addr);
    if (slot < 0) {
        unlock_ctx();
        return ESP_CODEC_DEV_NOT_FOUND;
    }
    rx = s_uac.devices[slot].role[UAC_ROLE_RX];
    tx = s_uac.devices[slot].role[UAC_ROLE_TX];
    unlock_ctx();

    if (dev_type == ESP_CODEC_DEV_TYPE_IN) {
        return copy_caps_to_user(&rx, ESP_CODEC_DEV_TYPE_IN, caps, count);
    }
    if (dev_type == ESP_CODEC_DEV_TYPE_OUT) {
        return copy_caps_to_user(&tx, ESP_CODEC_DEV_TYPE_OUT, caps, count);
    }

    int required = rx.cap_count + tx.cap_count;
    if (caps == NULL || *count == 0) {
        *count = required;
        return ESP_CODEC_DEV_OK;
    }
    if (*count < required) {
        *count = required;
        return ESP_CODEC_DEV_NO_MEM;
    }
    int idx = 0;
    for (int i = 0; i < rx.cap_count; i++) {
        caps[idx] = rx.caps[i];
        caps[idx].dev_type = ESP_CODEC_DEV_TYPE_IN;
        idx++;
    }
    for (int i = 0; i < tx.cap_count; i++) {
        caps[idx] = tx.caps[i];
        caps[idx].dev_type = ESP_CODEC_DEV_TYPE_OUT;
        idx++;
    }
    *count = idx;
    return ESP_CODEC_DEV_OK;
}

bool audio_codec_uac_is_open(uac_binding_t *b)
{
    bool opened = false;
    if (b == NULL) {
        return false;
    }
    if (!lock_ctx()) {
        return false;
    }
    if (b->resolved) {
        int slot = find_device_by_addr_locked(b->resolved_addr);
        if (slot >= 0) {
            opened = s_uac.devices[slot].role[UAC_ROLE_RX].opened ||
                     s_uac.devices[slot].role[UAC_ROLE_TX].opened;
        }
    }
    unlock_ctx();
    return opened;
}

esp_err_t audio_codec_uac_read(uac_binding_t *b, uint8_t *data, int size)
{
    ESP_RETURN_ON_FALSE(b != NULL && data != NULL && size > 0, ESP_CODEC_DEV_INVALID_ARG, TAG, "Invalid read args");
    if (!lock_ctx()) {
        return ESP_CODEC_DEV_TIMEOUT;
    }
    uac_open_handle_t *href = acquire_active_handle_locked(b, UAC_ROLE_RX);
    uac_host_device_handle_t handle = href ? href->handle : NULL;
    unlock_ctx();
    if (href == NULL || handle == NULL) {
        release_active_handle(href);
        ESP_LOGE(TAG, "UAC RX not opened");
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    int total = 0;
    esp_err_t out_ret = ESP_CODEC_DEV_OK;
    TickType_t start = xTaskGetTickCount();
    TickType_t budget = pdMS_TO_TICKS(UAC_DEFAULT_RW_TIMEOUT_MS);
    while (total < size) {
        if (__atomic_load_n(&href->closing, __ATOMIC_ACQUIRE)) {
            out_ret = ESP_CODEC_DEV_WRONG_STATE;
            break;
        }
        TickType_t elapsed = xTaskGetTickCount() - start;
        TickType_t wait = (elapsed < budget) ? (budget - elapsed) : 0;
        uint32_t bytes_read = 0;
        esp_err_t ret = uac_host_device_read(handle, data + total, (uint32_t)(size - total), &bytes_read, wait);
        total += (int)bytes_read;
        if (ret != ESP_OK) {
            if (ret == ESP_ERR_TIMEOUT && total < size) {
                ESP_LOGW(TAG, "UAC read short/timeout: got %d/%d bytes", total, size);
            }
            out_ret = esp_err_to_codec_err(ret);
            break;
        }
        if (total < size && bytes_read == 0) {
            ESP_LOGW(TAG, "UAC read returned 0 bytes: got %d/%d bytes", total, size);
            out_ret = ESP_CODEC_DEV_TIMEOUT;
            break;
        }
    }
    release_active_handle(href);
    return out_ret;
}

esp_err_t audio_codec_uac_write(uac_binding_t *b, uint8_t *data, int size)
{
    ESP_RETURN_ON_FALSE(b != NULL && data != NULL && size > 0, ESP_CODEC_DEV_INVALID_ARG, TAG, "Invalid write args");
    if (!lock_ctx()) {
        return ESP_CODEC_DEV_TIMEOUT;
    }
    uac_open_handle_t *href = acquire_active_handle_locked(b, UAC_ROLE_TX);
    uac_host_device_handle_t handle = href ? href->handle : NULL;
    uint32_t max_chunk = cfg_buffer_size();
    unlock_ctx();
    if (href == NULL || handle == NULL) {
        release_active_handle(href);
        ESP_LOGE(TAG, "UAC TX not opened");
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    int offset = 0;
    esp_err_t out_ret = ESP_CODEC_DEV_OK;
    while (offset < size) {
        if (__atomic_load_n(&href->closing, __ATOMIC_ACQUIRE)) {
            out_ret = ESP_CODEC_DEV_WRONG_STATE;
            break;
        }
        uint32_t chunk = (uint32_t)(size - offset);
        if (chunk > max_chunk) {
            chunk = max_chunk;
        }
        esp_err_t ret = uac_host_device_write(handle, data + offset, chunk, pdMS_TO_TICKS(UAC_DEFAULT_RW_TIMEOUT_MS));
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "UAC write failed at %d/%d: %s", offset, size, esp_err_to_name(ret));
            out_ret = esp_err_to_codec_err(ret);
            break;
        }
        offset += (int)chunk;
    }
    release_active_handle(href);
    return out_ret;
}

esp_err_t audio_codec_uac_set_mute(uac_binding_t *b, esp_codec_dev_type_t dev_type, bool mute)
{
    ESP_RETURN_ON_FALSE(b != NULL, ESP_CODEC_DEV_INVALID_ARG, TAG, "binding NULL");
    codec_uac_role_t role = (dev_type & ESP_CODEC_DEV_TYPE_IN) ? UAC_ROLE_RX : UAC_ROLE_TX;
    if (!lock_ctx()) {
        return ESP_CODEC_DEV_TIMEOUT;
    }
    uac_open_handle_t *href = acquire_active_handle_locked(b, role);
    uac_host_device_handle_t handle = href ? href->handle : NULL;
    unlock_ctx();
    if (href == NULL || handle == NULL) {
        release_active_handle(href);
        ESP_LOGE(TAG, "UAC device not opened");
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    esp_err_t ret = uac_host_device_set_mute(handle, mute);
    release_active_handle(href);
    return esp_err_to_codec_err(ret);
}

esp_err_t audio_codec_uac_set_volume_db(uac_binding_t *b, esp_codec_dev_type_t dev_type, float db)
{
    ESP_RETURN_ON_FALSE(b != NULL, ESP_CODEC_DEV_INVALID_ARG, TAG, "binding NULL");
    codec_uac_role_t role = (dev_type & ESP_CODEC_DEV_TYPE_IN) ? UAC_ROLE_RX : UAC_ROLE_TX;
    if (!lock_ctx()) {
        return ESP_CODEC_DEV_TIMEOUT;
    }
    uac_open_handle_t *href = acquire_active_handle_locked(b, role);
    uac_host_device_handle_t handle = href ? href->handle : NULL;
    unlock_ctx();
    if (href == NULL || handle == NULL) {
        release_active_handle(href);
        ESP_LOGE(TAG, "UAC device not opened");
        return ESP_CODEC_DEV_WRONG_STATE;
    }
    uint8_t volume = 0;
    if (db >= 0.0f) {
        volume = 100;
    } else if (db > -50.0f) {
        volume = (uint8_t)((db + 50.0f) * 2.0f + 0.5f);
    }
    esp_err_t ret = uac_host_device_set_volume(handle, volume);
    release_active_handle(href);
    return esp_err_to_codec_err(ret);
}
