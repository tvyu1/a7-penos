# A7-PenOS App 接入开发指南（SDK v1）

A7-PenOS 为有道词典笔 A7（RV1106 / ARMv7 uClibc / 640×172 横屏）提供了一套轻量化、崩溃隔离的独立进程 App 接入体系，支持一键使用 MIUIX 视觉壳层、离线 NPU 扫词 OCR、麦克风流式录音与可配置语音识别（ASR）。

---

## 1. 应用安装目录与 `app.json` 清单规范

`a7-shell` 桌面启动或收到 `a7-ctl app reload` 时，会自动扫描以下两个目录：

1. `/usr/share/a7os/apps/<app-id>/app.json`（系统内置应用）
2. `/userdisk/a7os/apps/<app-id>/app.json`（用户安装应用，同 `id` 优先覆盖系统目录）

### 清单字段说明

```json
{
  "api_version": 1,
  "id": "my-app",
  "name": "我的应用",
  "version": "1.0.0",
  "author": "Developer",
  "description": "一句话简介",
  "exec": "/userdisk/a7os/apps/my-app/my-app",
  "cwd": "/userdisk/a7os/apps/my-app",
  "icon": "scan",
  "color": "#2F7CF6",
  "permissions": ["scanner", "ocr", "audio", "asr", "net"]
}
```

- `icon` 内置可选：`scan`、`mic`、`file`、`lab`、`star`、`wifi`、`play`（默认）。
- `color` 支持 `#RRGGBB` 十六进制主色调。
- 启动时 `a7-shell` 会自动暂停自身 DRM/输入并向子进程注入环境变量：
  - `A7OS_IPC_SOCK=/run/a7os/ipc.sock`
  - `A7OS_APP_ID=<id>`
  - `A7OS_APP_DIR=<cwd>`
  - `A7OS_DATA_DIR=/userdata/a7os/apps/<id>`（自动创建）
  - `A7OS_SDK_API=1`
  - `LD_LIBRARY_PATH=/userdisk/a7os/lib:/usr/lib:/lib`
- **隔离与系统解耦**：
  - 每个 App 在独立会话/进程组（`setsid`/`setpgid`）运行，并施以 `oom_score_adj=+500`、`RLIMIT_CORE=0`、`RLIMIT_NOFILE=256`、`RLIMIT_NPROC=64`（系统 `a7-shell` 与 `S95watchdog` 处于 `-500` 保护态），内存泄露或异常崩溃绝不波及系统与 ADB/SSH。
  - 无论 App 正常退出、崩溃还是被强杀，`a7-shell` 都会清扫其整个进程组、强制关闭白光补光灯（`LED=0`）并安全重获 DRM 显示权。
  - **强制回收**：任何 App 卡死时，可在机身上长按 **电源键 + 语音键 3 秒**，或通过 ADB/SSH 运行 `a7-ctl app kill` 立即终止并返回桌面。
  - **全局控制中心（下拉菜单）**：所有通过 `liba7app.a` 构建的 App 自动获得与桌面一致的全局下拉控制中心——从屏幕顶部下滑或点击顶栏右侧状态胶囊即可展开，随时调节亮度、音量、补光灯开关、静音、截屏、息屏或一键返回桌面。

---

## 2. C SDK 头文件与静态库

运行 `make strip` 后在 `build/arm/` 生成：
- `liba7app.a`：独立应用壳层（DRM 90° NEON 旋转显示、125Hz 触摸、28px MIUIX 顶栏与返回键、**全局下拉控制中心**、共享中文字体、Toast、电源键休眠唤醒、SIGUSR1 截屏、崩溃自动关灯钩子）
- `liba7hal.a`：硬件与算法能力库（SC2356 扫描头含官方曝光/增益/翻转校准、离线 NPU/云端 OCR、ALSA 录音/播放、可配置 ASR、IPC 客户端、偏好配置）
- `liblvgl.a`：LVGL v9.2.2

### 头文件一览（`include/a7os/`）

| 头文件 | 核心能力 |
| --- | --- |
| `a7os/app.h` | `a7_app_init` / `a7_app_run` / `a7_app_content` / `a7_app_topbar_center` / `a7_app_set_status` / `a7_app_toast` / `a7_app_open_shade` / `a7_app_close_shade` |
| `a7os/scanner.h` | SC2356 V4L2 灰度帧采集（自动配置官方窗口/曝光/增益/翻转）、白光补光灯开关、RGB565 缩略图转换、PGM 导出 |
| `a7os/ocr.h` | 离线 RV1106 NPU 滑动多帧扫词（`a7_ocr_scan_begin/push_y8/finish`）、长条拼图导出（`a7_ocr_take_last_stitched_y8`）、可开关多行与数学格式配置 |
| `a7os/scan_session.h` | **学习/搜题扫描会话 SDK（v2）**：10s 多行续扫状态机、数学规整/LaTeX/Markdown 转换、连续正文+右对齐下部配图画布拼接、无损 PNG 与 JSON Study Bundle 导出（详见 [SCAN_STUDY_SDK.md](SCAN_STUDY_SDK.md)） |
| `a7os/audio.h` | ALSA 流式 16kHz 单声道 WAV 录音（含实时 RMS 电平）、WAV 播放、蜂鸣提示音 |
| `a7os/asr.h` | **原生有道云端 WebSocket ASR（`youdao_ws`，默认免 Key 开箱可用）** + OpenAI/Whisper 兼容 HTTP/HTTPS API 与自定义 Hook 降级 |
| `a7os/ipc_client.h` | `a7_ipc_call()` 向 `a7-shell` 发送单行 JSON IPC 请求 |

---

## 3. 扫词（OCR）与语音识别（ASR）配置

### 3.1 离线 NPU OCR（默认开箱离线）
将离线资产部署到设备（仅需执行一次）：
```powershell
powershell -ExecutionPolicy Bypass -File scripts/stage2/deploy_ocr_assets.ps1
```
配置文件位于 `/userdata/a7os/ocr.conf`（首次运行自动生成）：
```ini
provider=npu_local      # npu_local | http_api | hook
model_dir=/userdisk/a7os/models/ocr
lib_dir=/userdisk/a7os/lib
right_hand=1
```

### 3.2 语音识别 ASR 配置
配置文件位于 `/userdata/a7os/asr.conf`（首次运行自动生成）：
```ini
provider=youdao_ws      # youdao_ws（默认A槽原生免Key） | openai_compat | hook | local_only
device_sn=              # 留空自动读取设备 SN
auto_gain=1             # 轻量化自适应软件增益与限幅
url=https://api.siliconflow.cn/v1/audio/transcriptions
api_key=
model=FunAudioLLM/SenseVoiceSmall
language=zh
timeout_sec=15
insecure_tls=0
```
- **开箱即用**：默认 `provider=youdao_ws` 复用有道词典笔原生 WebSocket 语音通道（零 A 槽 `.so` 依赖，峰值内存 ~3.9 MiB，中英混合秒回）。
- **局域网/自定义降级**：可切换 `openai_compat`（含 `tools/lan_asr_server.py`）或 `hook`（`/userdisk/a7os/bin/asr_hook.sh`）。

---

## 4. 命令行工具与 IPC 接口

- `a7-ctl app list` / `a7-ctl app launch <id>` / `a7-ctl app kill` / `a7-ctl app reload`
- `a7-ocr --status` / `a7-ocr --pgm <file.pgm>` / `a7-ocr --capture`
- `a7-asr --status` / `a7-asr --wav <file.wav>` / `a7-asr --record 2500`

---

## 5. 系统守护机制（`S95watchdog`）

Slot B 内置独立守护脚本 `/etc/init.d/S95watchdog` + `/usr/bin/a7-watchdog.sh`（`oom_score_adj=-500`）：
- 每 5 秒巡检 `adbd`、`dropbear`、`a7-shell`（结合 `/run/a7os/app_active.pid` 避免误杀前台独立 App）；
- 监控 `/tmp` 内存盘占用（超过 80% 自动清理临时截屏/音频缓存）；
- 守护日志轮转写入 `/userdata/a7os/logs/guardian.log`。

---

## 6. 最小编译参考

参考完整示例 [apps/demo_scan_voice/main.c](../apps/demo_scan_voice/main.c)：
```bash
$TOOLCHAIN-gcc -std=c11 -O2 -march=armv7-a -mfpu=neon-vfpv4 -mfloat-abi=hard \
  --sysroot=$SYSROOT -I. -Iinclude -Isrc -Ithird_party -DLV_CONF_INCLUDE_SIMPLE -D_GNU_SOURCE \
  my_app.c build/arm/liba7app.a build/arm/liba7hal.a build/arm/liblvgl.a \
  -L$SYSROOT/usr/lib -ldrm -lpthread -lm -ldl -lstdc++ -o my-app
```
