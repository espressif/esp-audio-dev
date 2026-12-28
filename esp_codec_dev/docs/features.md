# esp_codec_dev 功能概览

本文档概述 `esp_codec_dev` 的主要能力与适用范围，覆盖公开 API、平台适配层、硬件 codec 驱动、硬件音频处理框架、数据布局和设备能力查询等功能。

## 1. 概述与定位

`esp_codec_dev` 是 ADF 中面向音频 codec 设备的统一驱动组件。应用通过 `esp_codec_dev_*` 完成播放、录音与控制；组件将硬件拆成三类可替换接口，便于同一套上层 API 对接不同芯片与数据通路：

- `audio_codec_ctrl_if_t`：控制通路（I2C、SPI），负责寄存器读写与设备识别。
- `audio_codec_data_if_t`：数据通路（I2S、片上 ADC、USB UAC），负责 PCM 收发与 bus 侧 channel order。
- `audio_codec_if_t`：芯片能力抽象；目前由 `hw_base`、`adc`、`dac` 与可选 `hw_proc` 组合实现。

应用侧典型调用顺序为：创建 `ctrl_if` / `data_if` / `codec_if` → `esp_codec_dev_new()` → `esp_codec_dev_open()` → `read` / `write` 及音量等控制 → `close` / `delete`。USB UAC 场景改由 UAC 管理器派生句柄，见第 8 节。

各 codec 的支持能力、硬件实测覆盖与使用限制见第 10 节与第 13 节；选型时可对照第 10 节矩阵。

## 2. 顶层设备 API

顶层 API 定义在 `include/esp_codec_dev.h`，绑定一个 `codec_if` 与一个 `data_if`，在 `open` 时统一下发采样格式并启用 ADC/DAC 方向。

| 功能 | API | 行为说明 |
| --- | --- | --- |
| 获取版本 | `esp_codec_dev_get_version()` | 返回组件版本字符串。 |
| 创建设备 | `esp_codec_dev_new()` | 绑定 `dev_type`、`codec_if`、`data_if`，返回 `esp_codec_dev_handle_t`。 |
| 打开设备 | `esp_codec_dev_open()` | 校验并规范化副本中的 `esp_codec_dev_sample_info_t`（不回写调用方），配置 data_if 与 codec，按方向启用 ADC/DAC。 |
| 读取录音数据 | `esp_codec_dev_read()` | 从 data_if 读取；若内存 layout 与硬件不一致，在组件内部做软件重排。 |
| 写入播放数据 | `esp_codec_dev_write()` | 必要时先做软件音量处理，再通过 data_if 写出。 |
| 关闭设备 | `esp_codec_dev_close()` | 禁用 data_if，并按策略禁用 ADC/DAC。 |
| 删除设备 | `esp_codec_dev_delete()` | 释放 `esp_codec_dev` 实例资源。 |
| 关闭策略 | `esp_codec_dev_set_disable_when_closed()` | 控制 `close` 时是否禁用底层 ADC/DAC，默认禁用。 |

`esp_codec_dev_open()` 使用 `esp_codec_dev_sample_info_t` 描述流格式，主要字段如下：

- `bits_per_sample`：采样位宽，支持 **8 / 16 / 24 / 32**。
- `channel`：通道数，范围 **1～ESP_CODEC_DEV_MAX_BUS_SLOT**（与 `channel_mask` 位宽一致，上限 16）。packed channel map 仍受 **ESP_CODEC_DEV_MAX_MAP_CHANNELS**（8）限制。
- `channel_mask`：启用的通道 mask；为 0 时内部使用与 `channel` 匹配的默认 mask，不回写调用方。
- `sample_rate`：采样率，范围 **8000～192000 Hz**。
- `mclk_multiple`：MCLK 与采样率倍率；为 0 时内部默认 **256**；24 bit 且非 3 的倍数时内部改为 **384**，不回写调用方。

I2S mode（STD、TDM、PDM 等）由 data interface 从底层 I2S channel 查询，不要在 `esp_codec_dev_sample_info_t` 中传入。参数校验与报错说明见 [FAQ.md](FAQ.md) 第 1 节。

## 3. 音量、静音与增益

输出侧优先使用 codec 硬件音量与 mute；硬件不支持时回退到软件音量或静音电平。输入侧通过 ADC 增益与 mute 接口控制。用户音量范围为 **0～100**（100 对应 0 dB，0 为静音）；可通过 `esp_codec_dev_set_vol_curve()` 自定义映射。

### 输出音量

| 功能 | API | 行为说明 |
| --- | --- | --- |
| 设置输出音量 | `esp_codec_dev_set_out_vol()` | 以 0-100 作为用户音量；若 codec 支持硬件音量，映射为 dB 后写寄存器；否则使用软件音量。 |
| 获取输出音量 | `esp_codec_dev_get_out_vol()` | 返回当前保存的用户音量值。 |
| 设置音量曲线 | `esp_codec_dev_set_vol_curve()` | 自定义音量到 dB 的映射曲线。 |
| 设置音量处理器 | `esp_codec_dev_set_vol_handler()` | 设置自定义 `audio_codec_vol_if_t`；未提供时使用内置软件音量。 |

默认音量曲线由组件内部维护。内置软件音量支持 8 / 16 / 24 / 32-bit PCM，具备饱和限幅与定点渐变以避免音量突变；启用软件音量时 `esp_codec_dev_write()` 会原地修改输入 buffer，写入 buffer 须可写。

### 输出静音

| 功能 | API | 行为说明 |
| --- | --- | --- |
| 设置输出静音 | `esp_codec_dev_set_out_mute()` | 优先使用 DAC 硬件 mute；不支持时使用软件音量降到静音电平。 |
| 获取输出静音状态 | `esp_codec_dev_get_out_mute()` | 返回当前输出静音标志。 |

### 输入增益与输入静音

| 功能 | API | 行为说明 |
| --- | --- | --- |
| 设置输入总增益 | `esp_codec_dev_set_in_gain()` | 对 ADC 输入通道设置统一增益，单位为 dB。 |
| 按通道设置输入增益 | `esp_codec_dev_set_in_channel_gain()` | 使用 `channel_mask` 对指定输入通道设置增益。 |
| 获取输入增益 | `esp_codec_dev_get_in_gain()` | 返回保存的输入增益值（多通道增益不同时返回通道 0 的增益）。 |
| 设置输入静音 | `esp_codec_dev_set_in_mute()` | 调用 ADC mute 能力。 |
| 获取输入静音 | `esp_codec_dev_get_in_mute()` | 返回当前输入静音标志。 |

## 4. 数据通道布局（data layout）

v2.0 引入 data layout，用于声明**用户内存中 PCM 各通道的排列顺序**。当硬件 bus order 与期望顺序不一致时，组件在 `read` / `write` 路径上按帧做软件重排（不对外暴露转换 API）。相关类型与 API 见 `include/esp_codec_dev_types.h`、`include/esp_codec_dev.h`。

| 功能 | API | 行为说明 |
| --- | --- | --- |
| 设置内存通道映射 | `esp_codec_dev_set_data_layout()` | 传入 `esp_codec_dev_channel_map_t`；优先通过硬件 channel mask 达成，否则启用软件重排。 |
| 用 label 设置通道映射 | `esp_codec_dev_set_data_layout_label()` | 例如 `"FL,RE,FR"`，按 codec 保存的 ADC label 映射到 channel map。 |
| 查询当前通道映射 | `esp_codec_dev_get_data_layout()` | 返回当前生效的内存 channel map。 |
| 用 label 查询映射 | `esp_codec_dev_get_data_layout_label()` | 将当前 map 反解为 ADC label 字符串。 |
| 更新 ADC 物理 label | `esp_codec_dev_set_adc_label()` | 在输入路径关闭时更新拷贝保存的 ADC 物理通道 label。 |
| 构造 channel map | `ESP_CODEC_DEV_CHANNEL_MAP(...)` / `ESP_CODEC_DEV_CHANNEL_MAP_NCH(...)` | 将逻辑声道到物理时隙的映射打包为 `map.value`。不足 8 路时用 `_NCH` 助手，尾部未用位置填 0。 |

layout 由两层 map 信息合成：

- `audio_codec_data_if_t.get_mode`：数据接口报告当前输入/输出 I2S 模式。
- `audio_hw_base_t.get_order_list`：codec 驱动声明芯片侧在不同通道数、I2S 模式下的 map。
- 组件内部由 `(channel, channel_mask)` 计算 bus 侧 data map（`codec_dev_map_from_mask` / `codec_dev_map_to_mask`）。

`esp_codec_dev` 组合上述结果得到最终内存顺序。规则与示例见 [data_layout/data_layout_logic.md](data_layout/data_layout_logic.md)、[data_layout/memory_data_layout.md](data_layout/memory_data_layout.md)。

## 5. 设备能力查询

`esp_codec_dev_get_caps()` 用于在打开流之前查询设备支持的采样格式组合，返回值写入 `esp_codec_dev_capability_t` 数组。`name` 是 codec 型号，供展示使用；指针指向驱动内的静态字符串，调用方不释放。`NULL` 表示该驱动未提供名字。同一设备的每条 capability 使用同一个名字。

| 模式 | 含义 |
| --- | --- |
| `ESP_CODEC_DEV_CAPS_MODE_FIXED` | 固定的 `channel + bits_per_sample + sample_rate` 元组。 |
| `ESP_CODEC_DEV_CAPS_MODE_FLEXIBLE` | 指定位宽、采样率列表；`max_channels` 为该方向支持的最大通道数。 |

当前除 `dummy` 外，各 codec 驱动均实现 `get_caps`。`dummy` 只控制功放，查询返回 `ESP_CODEC_DEV_NOT_SUPPORT`。UAC 按 USB alt setting 返回能力。详见第 13 节与第 10 节矩阵。

## 6. 寄存器访问与调试

寄存器 API 经 `codec_if->hw_base` 转发至各 codec 驱动，用于 bring-up 与现场调试；是否支持取决于驱动是否实现对应 ops。

| 功能 | API | 适用范围 |
| --- | --- | --- |
| 读寄存器 | `esp_codec_dev_read_reg()` | 支持 `get_reg` 的 codec。 |
| 写寄存器 | `esp_codec_dev_write_reg()` | 支持 `set_reg` 的 codec。 |
| dump 寄存器 | `esp_codec_dev_dump_reg()` | 支持 `dump_reg` 的 codec。 |

控制通路通常由 `audio_codec_new_i2c_ctrl()` 或 `audio_codec_new_spi_ctrl()` 提供；寄存器宽度、地址格式与 dump 范围因芯片而异。

## 7. 硬件音频处理框架

> **注意**：硬件音频处理框架及各芯片的高级特性（如 ALC、DRC、EQ、Line、Auto/Soft Mute、VAD 等）目前仍**处于测试阶段**，后续版本会持续完善接口与驱动实现。

v2.0 将 ALC、DRC、EQ、Line、Mute、VAD 等芯片侧音频处理模块纳入统一框架。应用只需通过 `esp_codec_dev_new()` 创建 `esp_codec_dev_handle_t`（且底层 `codec_if` 已打开）即可直接调用 `esp_audio_hw_*()`，无需单独创建处理句柄；其中部分功能在**未调用 `esp_codec_dev_open()` 打开音频流或已关闭流时依然有效**——例如低功耗 VAD 无需打开流，可直接按 `esp_audio_hw_vad_init()` → `esp_audio_hw_vad_enter_sleep()` → `esp_audio_hw_vad_enable()` 配置并生效（ALC、DRC、EQ、Line、Mute 等同样不强制要求流已打开，可在 `open()` 前或 `open()` 后配置）。应用侧头文件位于 `include/hw_proc/`（如 `esp_audio_hw_alc.h`、`esp_audio_hw_vad.h`）；驱动侧实现表位于 `interface/esp_audio_hw_proc_if.h`。芯片通过 `audio_codec_if_t.hw_proc`（类型 `esp_audio_hw_proc_ops_t`）提供实现表，未实现的类型返回 `ESP_CODEC_DEV_NOT_SUPPORT`。

| 处理类型 | 主要 API |
| --- | --- |
| ALC | `esp_audio_hw_alc_init()`、`esp_audio_hw_alc_set_gain()`、`esp_audio_hw_alc_set_channel_mask()`、`esp_audio_hw_alc_set_noise_gate()` |
| DRC | `esp_audio_hw_drc_init()`、`esp_audio_hw_drc_set_offset_gain()`、`esp_audio_hw_drc_enable()` |
| EQ | `esp_audio_hw_eq_set_cfg()`、`esp_audio_hw_eq_set_band_para()`、`esp_audio_hw_eq_enable()`、`esp_audio_hw_eq_dump_info()` |
| Line | `esp_audio_hw_line_enable_in()`、`esp_audio_hw_line_enable_out()` |
| Mute | `esp_audio_hw_auto_mute_set_cfg()`、`esp_audio_hw_auto_mute_enable()`、`esp_audio_hw_soft_mute_set_cfg()`、`esp_audio_hw_soft_mute_enable()` |
| VAD | `esp_audio_hw_vad_init()`、`esp_audio_hw_vad_enter_sleep()`、`esp_audio_hw_vad_enable()`、`esp_audio_hw_vad_reset()`、`esp_audio_hw_vad_get_status()`、`esp_audio_hw_vad_set_event_cb()`、`esp_audio_hw_vad_get_frame_info()`、`esp_audio_hw_vad_read_frame()` |

示例（ALC）：

```c
#include "esp_audio_hw_alc.h"

esp_audio_hw_alc_cfg_t alc_cfg = ESP_AUDIO_HW_ALC_CFG_DEFAULT();
esp_audio_hw_alc_init(dev, &alc_cfg);
esp_audio_hw_alc_set_gain(dev, -12.0f);
```

| Codec | 已实现硬件音频处理 |
| --- | --- |
| `ES8311` | ALC、DRC、Mute |
| `ES7210` | ALC、Mute |
| `ES8388` | ALC、Line |
| 其他 codec | 当前未提供可启用的硬件音频处理实现（EQ、VAD 等接口由框架提供，待芯片驱动后续实现或开放） |

## 8. 数据通路实现

数据通路决定 PCM 如何进出芯片或 USB 设备，并与 control 通路独立组合。

### I2S data interface

`audio_codec_new_i2s_data()` 对接 ESP-IDF I2S driver，提供读写、格式配置与 layout 查询。

- 支持 STD、TDM、PDM TX、PDM RX 模式。
- 支持 TX/RX 全双工；同一 I2S port 上可多 `data_if` 实例协同。
- peer 已使用更宽 slot 时，可重配 slot bit width 以对齐。
- 实现 `get_mode`、`get_fmt`、`get_bus_info`，参与 data layout 推导。
- 共享端口场景维护 per-port 上下文、互斥与 peer enable 状态。

### 内部 ADC data interface

`audio_codec_new_adc_data()` 面向无外部 ADC codec 的录音场景，仅支持输入。

- ADC continuous mode；pattern 或 single unit 配置通道。
- `set_fmt` 按 `channel` 与 `channel_mask` 选择 pattern；`read` 输出中心化 PCM（16/32 bit）。
- 不支持 write、I2S mode 与 order 查询。

### USB UAC（多设备管理器）

UAC 通过 `esp_codec_dev_uac.h` 管理器暴露，依赖 `CONFIG_CODEC_UAC_SUPPORT` 与 `espressif/usb_host_uac`。应用安装 USB Host 后，由管理器派生标准 `esp_codec_dev` 句柄，无需手动拼装 `codec_if` / `data_if`：

```c
static void uac_event_cb(const esp_codec_dev_uac_event_info_t *info, void *ctx)
{
    if (info->event == ESP_CODEC_DEV_UAC_EVENT_CONNECTED) {
        // info->addr, info->dev_type (IN / OUT / IN_OUT)
    }
}

esp_codec_dev_uac_install(&(esp_codec_dev_uac_cfg_t){
    .connect_timeout_ms = 15000,
    .event_cb = uac_event_cb,
});
esp_codec_dev_uac_select_t sel = { .mode = ESP_CODEC_DEV_UAC_SELECT_FIRST, .dev_type = ESP_CODEC_DEV_TYPE_OUT };
esp_codec_dev_handle_t spk = esp_codec_dev_uac_new_dev(&sel);
// 之后使用标准 esp_codec_dev_* 接口
esp_codec_dev_uac_del_dev(spk);
esp_codec_dev_uac_uninstall();
```

要点：

- 多设备：按 USB `addr` 管理，上限 `CONFIG_CODEC_UAC_MAX_DEVICES`。
- 选择策略：`ESP_CODEC_DEV_UAC_SELECT_FIRST` / `BY_ADDR`。
- 连接/断开：在 `esp_codec_dev_uac_install()` 时注册 `event_cb`，接收 `ESP_CODEC_DEV_UAC_EVENT_CONNECTED` / `ESP_CODEC_DEV_UAC_EVENT_DISCONNECTED`（按 USB 地址聚合 IN/OUT）。回调在 UAC 驱动任务中执行，勿阻塞。
- 轮询：仍可用 `esp_codec_dev_uac_get_num()` / `esp_codec_dev_uac_get_info()` 获取快照。
- 断开限制：当前版本对「已枚举但从未 open 的设备」不会触发断开回调，需依赖轮询或后续 USB Host `DEV_REMOVED` 支持。
- 派生句柄由用户 `esp_codec_dev_uac_del_dev()` 释放；`uninstall()` 前须释放所有派生句柄。
- 设备断连后已 open 的流上 `read` / `write` 返回 `ESP_CODEC_DEV_WRONG_STATE`；断连会清除已解析的 binding，再次 open 会重新解析。

## 9. 控制与 GPIO 通路

控制与 GPIO 接口由 codec 驱动在初始化时使用，应用通常通过工厂函数创建后传入 `codec_cfg`。

### I2C 控制接口

`audio_codec_new_i2c_ctrl()` 基于 `i2c_master`，提供 `open` / `read_reg` / `write_reg` / `get_info` / `close`。调用方须先 `i2c_new_master_bus()` 并传入 `bus_handle`。`audio_codec_i2c_cfg_t.addr` 采用 **8-bit 地址**（含 R/W 位，如 `ES8311_CODEC_DEFAULT_ADDR = 0x30`），底层传给 `i2c_master` 时会使用 `addr >> 1`。`get_info` 用于识别同一物理 I2C 设备。

### SPI 控制接口

`audio_codec_new_spi_ctrl()` 提供 SPI 初始化、寄存器读写与 `get_info`（CS 等）。注意 `SPI1_HOST` 会被拒绝，且 `0` 不会映射为 `SPI2_HOST`。

### GPIO 接口

`audio_codec_new_gpio()` 提供配置、set/get 与 ISR 注册，供 PA、reset、IRQ 等板级引脚使用。当 `gpio_if != NULL` 时，未使用的 `pa_cfg.pa_pin` 与 `reset_cfg.reset_pin` 须显式设为 `-1`（零初始化的 `0` 对应 GPIO0）。

### 多实例引用计数

`ES8311`、`ES8388`、`ES8389` 通过 `audio_codec_ctrl_ref.h`（`audio_codec_ctrl_ref_acquire()` / `audio_codec_ctrl_ref_release()`）对同一 I2C 控制设备做引用计数：相同物理设备只 open 一次，最后一个逻辑实例 close 时才真正关闭硬件。在同一芯片上创建第二个逻辑实例时，请保持 `gpio_if = NULL` 且 `pa_cfg.pa_pin = -1`，避免重复初始化 PA 引脚电平；释放资源时须先 `audio_codec_delete_codec_if()` 再删除 `ctrl_if`/`gpio_if`/`data_if`。

## 10. 支持的 codec 矩阵

以下矩阵用于选型与确认 v2.0 配置模型；与 README 芯片列表互补，列出版本差异与能力细项。各芯片厂商在线文档见 [codec_datasheets.md](codec_datasheets.md)。

**硬件实测**列：`Y` 表示已在本组件 `test_apps` 中完成实机验证；`N` 表示驱动仍可编译使用，但 v2.0 尚未完成硬件实测。数据通路实测状态见本节末尾。

### 播放/录音与配置模型

| Codec | 类型 | 播放 | 录音 | 配置模型 | 硬件实测 | 说明 |
| --- | --- | --- | --- | --- | :---: | --- |
| `ES8311` | ADC + DAC codec | Y | Y | 新模型（完整） | Y | `sys_cfg`、`adc_cfg`、`dac_cfg`、`pa_cfg`；caps、order、label、多实例引用计数。 |
| `ES7210` | ADC | N | Y | 新模型（子集） | Y | `sys_cfg`、`adc_cfg`；order、label、ALC、Mute。 |
| `ES7243` | ADC | N | Y | 新模型（子集） | Y | `adc_cfg`；ADC label。 |
| `ES7243E` | ADC | N | Y | 新模型（子集） | Y | `adc_cfg`；order、label。 |
| `ES8156` | DAC | Y | N | 新模型（子集） | N | `pa_cfg`；DAC 与 PA 控制。 |
| `ES8374` | ADC + DAC codec | Y | Y | 新模型（子集） | N | `sys_cfg`、`adc_cfg`、`dac_cfg`、`pa_cfg`（驱动当前仅使用 `sys_cfg.is_master` 与 `pa_cfg`）；v2.0 尚未完成硬件实测。 |
| `ES8388` | ADC + DAC codec | Y | Y | 新模型（子集） | Y | `sys_cfg`、`pa_cfg`；ALC、Line、order、多实例引用计数。 |
| `ES8389` | ADC + DAC codec | Y | Y | 新模型（完整） | Y | `sys_cfg`、`adc_cfg`、`dac_cfg`、`pa_cfg`；order、label、多实例引用计数。 |
| `AW88298` | Smart amplifier | Y | N | 新模型（子集） | Y | `pa_cfg`（仅使用 `hw_gain`，不使用 `pa_pin`）、`reset_cfg`（仅在 `open()` 复位）；作为 DAC path。 |
| `TAS5805M` | Class-D amplifier | Y | N | 新模型（子集） | N | `sys_cfg`、`pa_cfg`、`reset_cfg`。 |
| `ZL38063` | DSP / voice processor | Y | N | 新模型（子集） | N | `pa_cfg`、`reset_cfg`；含固件与 Twolf API。 |
| `CJC8910` | ADC + DAC codec | Y | Y | 新模型（子集） | N | `pa_cfg`；ADC 侧能力有限。 |
| `dummy` | 虚拟 codec / 无控制芯片 stub | Y | N | 新模型（子集） | Y | `pa_cfg`；用于无外部 codec 或无需软件控制的通路（如 PDM TX、内部 DAC），可选 PA 控制（已随 ESP32-C3-Lyra 实测）。 |
| `UAC` | USB Audio Class | Y | Y | UAC 专用模型 | Y | 能力由 USB alt setting 枚举。 |
| `template_codec` | 驱动模板 | Y | Y | 完整新模型示例 | N | 新增 codec 驱动参考。 |

### 能力矩阵

| Codec | ADC ops | DAC ops | PA 控制 | HW proc | `get_caps` | `get_order_list` | ADC label | 多实例复用 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `ES8311` | Y | Y | Y | ALC/DRC/Mute | Y | Y | Y | Y |
| `ES7210` | Y | N | N | ALC/Mute | Y | Y | Y | N |
| `ES7243` | Y | N | N | N | Y | N | Y | N |
| `ES7243E` | Y | N | N | N | Y | Y | Y | N |
| `ES8156` | N | Y | Y | N | Y | N | N | N |
| `ES8374` | Y | Y | Y | N | Y | N | N | N |
| `ES8388` | Y | Y | Y | ALC/Line | Y | Y | N | Y |
| `ES8389` | Y | Y | Y | N | Y | Y | Y | Y |
| `AW88298` | N | Y | 芯片内/复位 | N | Y | N | N | N |
| `TAS5805M` | N | Y | Y | N | Y | N | N | N |
| `ZL38063` | N | Y | Y | N | Y | N | N | N |
| `CJC8910` | 仅增益 | Y | 随 DAC/close（无独立 pa.enable） | N | Y | N | N | N |
| `dummy` | N | Y | Y | N | N | N | N | N |
| `UAC` | Y | Y | N | N | Y | N | N | N |
| `template_codec` | Y | Y | Y | N | Y | Y | Y | N |

### 数据通路实测状态

| 数据通路 | 说明 | 硬件实测 |
| --- | --- | :---: |
| I2S STD / TDM | `audio_codec_new_i2s_data()`，随已实测 codec 板级用例覆盖 | Y |
| I2S PDM TX | PDM 扬声器输出（如 ESP32-C3-Lyra） | Y |
| I2S PDM RX | PDM 麦克风输入 | N |
| 片上 ADC | `audio_codec_new_adc_data()` | Y |
| USB UAC | `esp_codec_dev_uac_*` 管理器 | Y |

## 11. 读写路径上的 layout 与位宽转换

当内存 layout 或位宽与硬件不一致时，`esp_codec_dev_read()` / `esp_codec_dev_write()` 在内部按帧做通道重排、位宽转换或缺失通道补零；应用无需也不应直接调用内部转换例程。通道顺序可用十六进制 digit 表示，例如 `0x1324` 表示 ch1、ch3、ch2、ch4。规则见 [data_layout/data_layout_logic.md](data_layout/data_layout_logic.md)。

## 12. 配置模型与默认接口工厂

v2.0 将各 codec 公共配置收敛到分组子结构，便于与 `audio_codec_new()` 及芯片专用 `*_codec_new()` 共用同一套字段语义。`audio_hw_*_cfg_t` 定义在 `interface/audio_codec_hw_cfg.h`；工厂配置 `audio_codec_cfg_t` 与 `audio_codec_new()` 定义在 `esp_codec_dev_defaults.h`；`audio_codec_if.h` 仅保留运行时接口与 `audio_codec_delete_codec_if()`。

| 结构 | 作用 |
| --- | --- |
| `audio_hw_sys_cfg_t` | codec 主从模式、是否不使用 MCLK。 |
| `audio_hw_adc_cfg_t` | ADC / microphone 配置，含 digital mic 与 ADC channel label。 |
| `audio_hw_dac_cfg_t` | DAC reference / loopback 与输出负载模式（`headphone`，供支持模拟输出负载切换的芯片及自定义驱动使用）。 |
| `audio_hw_pa_cfg_t` | PA GPIO（未用且 `gpio_if != NULL` 时须为 `-1`）、有效电平、硬件增益。 |
| `audio_hw_reset_cfg_t` | reset GPIO（未用且 `gpio_if != NULL` 时须为 `-1`）与有效电平。 |
| `audio_hw_int_cfg_t` | 中断 GPIO 引脚与有效电平配置（供支持主机中断的芯片及自定义驱动使用）。 |
| `audio_codec_cfg_t` | 组合配置：`ctrl_if`、`gpio_if` 与上述子配置（含 `int_cfg`）。 |

| API | 功能 |
| --- | --- |
| `audio_codec_new()` | 按名称创建 codec interface（内置 Kconfig 驱动 + 通过 `AUDIO_CODEC_REGISTER()` 链接期注册的外部描述符；UAC 使用独立 UAC 管理器）。`codec_cfg` 可为芯片专用 cfg，或在描述符提供 `build_chip_cfg` 时使用 `audio_codec_cfg_t`。 |
| `audio_codec_new_i2c_ctrl()` | 创建 I2C 控制接口。 |
| `audio_codec_new_spi_ctrl()` | 创建 SPI 控制接口。 |
| `audio_codec_new_i2s_data()` | 创建 I2S 数据接口。 |
| `audio_codec_new_adc_data()` | 创建内部 ADC 数据接口。 |
| `esp_codec_dev_uac_install()` / `esp_codec_dev_uac_new_dev()` | 安装 UAC 管理器并派生句柄。 |
| `audio_codec_new_gpio()` | 创建 GPIO 操作接口。 |

外部 codec：实现 `audio_codec_if_t` 与芯片 `*_codec_new()` 后，可直接把 `codec_if` 交给 `esp_codec_dev_new()`；若需通过 `audio_codec_new("name", …)` 创建，在文件作用域使用 `AUDIO_CODEC_REGISTER(name, create, cfg_size, build_chip_cfg)` 注册描述符。名称必须是有效且唯一的 C 标识符；内置 codec 同名时以内置实现为准，运行时会打印一条 warning，提示关闭对应的 `CONFIG_CODEC_*_SUPPORT` 以启用注册驱动。描述符在链接期收集，不执行运行时分配，也不支持注销。`cfg_size` 必须非零，允许等于 `sizeof(audio_codec_cfg_t)`。同 size 且 `build_chip_cfg` 为 NULL 时直通 `create`；同 size 且提供 builder 时仅使用 `audio_codec_cfg_t` 路径。`create` 必须把需要的字段拷出 cfg；通过 `audio_codec_cfg_t` 路径创建的临时 chip cfg 会在 `create` 返回后立刻释放。

注册描述符所在组件必须完整参与链接。可以在该组件的 `CMakeLists.txt` 中设置：

```cmake
idf_component_set_property(${COMPONENT_NAME} WHOLE_ARCHIVE TRUE)
```

若不希望完整链接整个组件，也可以只强制引入注册符号：

```cmake
target_link_libraries(${COMPONENT_LIB} INTERFACE "-u audio_codec_desc_my_codec")
```

不在 `audio_codec_cfg_t` 内的芯片专属字段应放在芯片 `*_codec_cfg_t` 中，通过 `cfg_size == chip_cfg_size` 直通；`build_chip_cfg` 从 `audio_codec_cfg_t` 构建芯片 cfg（可为 NULL，此时只接受芯片专用 cfg，若其 size 等于 `audio_codec_cfg_t` 则把入参当作芯片 cfg 直通）。

内置 codec 均既可直接调用芯片专用构造函数（如 `es8311_codec_new()`），也可通过 `audio_codec_new()` 统一工厂入口创建；若需配置 `audio_codec_cfg_t` 之外的芯片专属字段，可向 `audio_codec_new()` 传入芯片专用 `*_codec_cfg_t`。更多迁移与字段对照见 [api_migration_guide.md](api_migration_guide.md)。

## 13. 当前支持范围与限制

1. 各 codec 的 `codec_cfg` 均已迁到公共子配置模型，差异主要体现在按硬件能力选用的子配置子集；具体能力支持与硬件实测状态见第 10 节与第 8 条。
2. `ES8311` 与 `ES8389` 的 `dac_cfg` 已结构化，当前驱动仅使用 `ref_enable` 区分是否启用内部参考路径（`ref_dac_ch`、`real_adc_data_ch`、`headphone` 暂未使用）。
3. `ES7210` 的 `adc_cfg.digital_mic` 字段当前驱动暂未使用。
4. `dummy` 不实现 `get_caps`，查询返回 `ESP_CODEC_DEV_NOT_SUPPORT`。其余 codec 驱动已实现。
5. data layout 依赖 codec 实现 `get_order_list`，以及 data_if 实现 `get_mode`（用于方向 mode）；slot mask 与 map 的换算由组件内部完成。label API 另外依赖 codec 实现 `get_adc_label`。
6. 硬件音频处理（ALC、DRC、EQ、Line、Mute、VAD 等）实际覆盖集中在 ES8311、ES7210、ES8388，目前仍处于测试阶段，后续版本会持续完善与更新；`audio_hw_dac_cfg_t.headphone` 与 `audio_hw_int_cfg_t` 分别用于模拟输出负载切换和主机中断引脚配置，供具备对应硬件能力的芯片及自定义驱动使用。
7. 内置静态表覆盖了全部 Kconfig 可选 codec；UAC 通过独立管理器创建，自定义驱动可通过 `AUDIO_CODEC_REGISTER()` 链接期注册，或继续调用专用 `*_codec_new()`。
8. v2.0 硬件实测已覆盖 ES7210、ES7243、ES7243E、ES8311、ES8388、ES8389、AW88298、dummy，以及片上 ADC、USB UAC、I2S PDM TX；其余 codec 与 PDM RX 有待实机验证（见第 10 节）。

更详细的 API 与配置迁移说明见 [api_migration_guide.md](api_migration_guide.md)。

## 相关文档

- [api_migration_guide.md](api_migration_guide.md)：API 与 `codec_cfg` 迁移说明。
- [codec_datasheets.md](codec_datasheets.md)：各芯片厂商在线文档入口。
- [FAQ.md](FAQ.md)：常见问题与排查建议。
- [data_layout/data_layout_logic.md](data_layout/data_layout_logic.md)：data layout 设置逻辑。
- [data_layout/memory_data_layout.md](data_layout/memory_data_layout.md)：内存通道布局说明。
- [data_layout/adc_label.md](data_layout/adc_label.md)：硬件原理图 label 与内存 label 的关系。
- [i2s_driver/esp32_i2s_driver.md](i2s_driver/esp32_i2s_driver.md)：ESP32 I2S 基础行为说明。
- [i2s_driver/i2s_compatibility_guide.md](i2s_driver/i2s_compatibility_guide.md)：I2S v6.0 行为与旧版本差异。
- [i2s_driver/i2s_tdm_std_mixmode_guide.md](i2s_driver/i2s_tdm_std_mixmode_guide.md)：I2S TDM/STD 混用说明。
