# A7-PenOS v2.3

专为 **有道词典笔 A7**（`Y09` / 瑞芯微 `RV1106G`，单核 ARM Cortex-A7 NEON，90 MiB Linux 可见内存 / 0 Swap，640×172 RGB565 DRM 屏幕）打造的轻量级 **LVGL 9.2.2 + 精简 uClibc 双系统桌面操作系统**。

## 配套独立开源应用与生态

| 项目 | 仓库 | 说明 |
| --- | --- | --- |
| **A7-PenOS**（本仓库） | https://github.com/tvyu1/a7-penos | 精简双系统桌面 OS、HAL/App SDK、B 槽构建与安全刷机脚本 |
| **a7-music（笔上音乐）** | https://github.com/tvyu1/a7-music | 原生 LVGL 播放器 + `a7-playerd` + Rust `a7-musicd` 多音源聚合 |
| **a7-ai-client（AI 助手）** | https://github.com/tvyu1/a7-ai-client | 流式 Markdown、2D 数学公式渲染、扫描拼图搜题、联网搜索与 OCR/ASR/TTS |
| **BiliNext / BiliPen（笔上哔哩）** | https://github.com/tvyu1/bilinext · https://github.com/tvyu1/bilipen | 独立开源 B 站客户端（请直接前往对应仓库获取） |

> 提示：本仓库**不包含**任何个人 API Key、Wi-Fi 密码、Cookie、设备序列号，也**不包含**有道闭源 OCR 模型文件（请在本地从自己设备的原厂 A 槽提取）。

## 系统架构与安全设计

- **双槽无损共存（防变砖）**：
  - **Slot A (`p1`..`p9`)**：完整保留原厂有道固件，不修改、不刷写，也不触碰触控 IC Flash，随时可无损切回原厂。
  - **Slot B (`rootfs_b` / `/dev/mmcblk0p10`)**：独立精简的 uClibc `ext4` 根文件系统，通过 `scripts/stage2/build_rootfs_b.sh` 白名单构建，执行 ELF `DT_NEEDED` 依赖闭包验证与 `e2fsck -fn` 检查。
  - **双系统切换**：正常开机默认进入原厂 A 槽；开机按住语音键或在原厂内同时长按「语音键 + 电源键」1.5 秒进入 B 槽 A7-PenOS（由 `a7-boot-key` 与 `skip_login.sh` 驱动）。
- **极致轻量化**：纯 C11 桌面外壳 `a7-shell`（约 1.3 MiB，零 `libstdc++` 依赖）+ LVGL 9.2.2 + 解耦静态 SDK（`liba7app.a` & `liba7hal.a`），严格 `< 4 KiB` 栈帧约束。

## 核心特性（v2.3.0）

- **MIUIX 风格暗色 640×172 桌面 (`a7-shell`)**：顶部下拉控制中心（含通知中心抽屉、亮度/音量/Wi-Fi/省电快捷开关）、左右边缘侧滑返回、仿 HyperOS 唤醒锁屏、CPU + RKNPU 实时性能浮窗、低电量智能降亮与提醒、完整文件管理器。
- **内置中文拼音输入法与跨应用剪贴板**：纯 C11 414 音节 / 2,725 字 / 742 词库拼音引擎（约 37 KiB `.rodata`），支持全拼/简拼/联想词与 `0600` 原子剪贴板（文件管理、Wi-Fi、应用内均可直接输入）。
- **五页签系统设置中心**：显示与电源、扫描与 AI（支持笔端直接编辑 `0600` 权限 `/userdata/a7os/ai.conf`）、应用管理、时间与存储、关于设备。
- **系统服务与 CLI 工具链**：
  - `S25timesync` / `a7-timesync.sh`：Wi-Fi 连通后 HTTPS 优先自动校时并写回 `/dev/rtc0`。
  - `a7-backup`：用户数据备份/校验/恢复（默认排除 `ai.conf` 等敏感配置）。
  - `a7-pkg`：`.a7pkg` 应用包管理（严格校验 `app_id`、拒绝符号链接与路径穿越）。
  - `a7-doctor`：17 项系统健康与安全自检（支持 `--json` 与 `--quiet`）。
  - `a7-ctl`（含 `clip` / `notify` IPC）、`a7-ai`、`a7-ocr`、`a7-asr`、`a7-watchdog.sh`。
- **精简 B 槽策略**：系统镜像默认仅内置精简核心与 `demo-scan-voice` 示例，AI 助手、笔上音乐、笔上哔哩等重磅应用以独立包部署在 `/userdisk/a7os/apps/`，便于独立升级维护。源码 `apps/` 目录下仍保留完整的学习、单词、笔记、计算器、时钟、阅读器、录音、终端等参考与工具源码，可按需编译。

## 硬件能力支持

- **屏幕**：640×172 RGB565 DRM/KMS，软件 270° 旋转，60fps 流畅交互
- **触控与按键**：`axs_ts` 多点触控（手势防误触、边缘侧滑）、电源键、语音键、笔头按压开关
- **扫描头**：高速灰度帧采集 + 多行拼接 / 一目十行 / 数学公式 / 题图拼图，支持调用本机原厂 RKNN OCR 模型
- **音频与网络**：ALSA 16kHz 录音与播放、`wpa_supplicant`/`dhcpcd` Wi-Fi、Dropbear SSH、USB ConfigFS ADB

## 快速配置 AI（可选）

将仓库根目录的 [ai.conf.example](ai.conf.example) 复制为 `ai.conf` 并填入自己的 Key（切勿提交到 Git）：

```powershell
adb push ai.conf /userdata/a7os/ai.conf
adb shell "chmod 600 /userdata/a7os/ai.conf"
```

也可以直接在 B 槽桌面的「设置 → 扫描与 AI」中通过内置拼音键盘填写。

## 离线构建与测试（WSL2）

需要 ARMv7 uClibc 交叉工具链（默认 `/root/openfalcon_build/build/r3-toolchain`）及已拉取的 `third_party/lvgl/`（可通过 `scripts/fetch_lvgl.sh` 获取）：

```bash
make test                                 # 宿主机 C11 单元测试
make asan-test                            # ASan + LSan + UBSan 内存安全回归
make fuzz-test                            # 16,200 组确定性解析与存储模糊测试
make -j$(nproc) strip                     # 多核交叉编译并 strip 所有 ARMv7 二进制
bash scripts/stage2/build_rootfs_b.sh     # 构建 B 槽 rootfs_b.ext4（不含真实 Wi-Fi 凭据）
```

## 刷入与部署（Windows PowerShell）

脚本默认自动检测已连接的唯一 ADB 设备（多台设备时请传 `-Serial <序列号>`）。

1. **备份原厂关键分区（务必先执行！）**：
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\stage2\backup_partitions.ps1
   ```
2. **刷入 B 槽镜像（仅写入空闲 `/dev/mmcblk0p10`）**：
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\stage2\flash_rootfs_b.ps1 -RebootToSlotB
   ```
3. **安装双系统按键切换钩子**：
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\stage2\install_boot_combo.ps1
   ```
4. **增量更新 B 槽系统二进制**：
   ```powershell
   powershell -ExecutionPolicy Bypass -File scripts\deploy_os_v2.ps1
   ```

## 文档索引

- [架构与开发指南](docs/OS_ARCHITECTURE_V2.md)
- [OpenAI 兼容 AI SDK 指南](docs/AI_SDK.md)
- [应用 SDK 指南](docs/APP_SDK.md)
- [扫描与学习 SDK 指南](docs/SCAN_STUDY_SDK.md)
- [v2.x 演进路线与验证记录](docs/OS_V2_ROADMAP.md)

## 免责声明与开源协议

本项目采用 [MIT License](LICENSE) 开源，仅用于学习与技术研究。刷机存在一定风险，请务必先完整备份原厂分区；作者不对因操作不当导致的设备损坏或数据丢失承担责任。
