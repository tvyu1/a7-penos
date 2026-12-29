# A7-PenOS v2.2 系统架构与完整开发手册

> **硬件平台**：有道词典笔 A7（Rockchip RV1106G 单核 ARMv7-A NEON/VFPv4，Linux 5.10.160，uClibc-ng，**90.0 MiB RAM / 0 Swap**，`640×172` 逻辑 / `172×640` 物理 RGB565 DRM，`/userdisk` 21 GiB）
> **部署形态**：B 槽（`/dev/mmcblk0p10`）独立轻量化双系统，**零触碰 A 槽（`p1`..`p9`）与触控 Flash**，可随时通过系统切换或按键回到原厂系统。

---

## 1. 系统整体分层架构

```mermaid
flowchart TD
    subgraph UserSpace["用户空间应用层（640×172 原生 LVGL 9.2.2）"]
        Shell["a7-shell 桌面壳 (1.3M 纯C 零libstdc++)<br/>桌面启动器 / 5栏设置中心 / 唤醒锁屏 / 通知抽屉<br/>全局下拉控制中心 / 拼音软键盘 / 文件管理 / 系统监控"]
        Apps["第一方原生应用 (/usr/share/a7os/apps/, 共 9 款)<br/>AI扫题 · 单词记忆 · 错题笔记 · 科学计算器<br/>专注时钟 · 离线阅读 · 录音笔记 · 系统终端 · 扫词示例"]
        Third["第三方用户应用 (/userdisk/a7os/apps/)<br/>a7-pkg (.a7pkg) 安装/卸载/自动刷新桌面"]
    end

    subgraph SDK["双静态 SDK 层（应用与系统解耦）"]
        AppSDK["liba7app.a<br/>统一28px顶栏 · 统一下拉栏与通知中心 · 全局返回手势<br/>中英文拼音软键盘 (a7_ime_open + 剪贴板) · 性能悬浮窗"]
        HalSDK["liba7hal.a<br/>100fps扫描头+NPU OCR+拼图 · 原生有道WS ASR · OpenAI SDK<br/>拼音引擎 · 剪贴板/通知总线 · 离线双语词典 · SM-2 · 计算器 · 错题存储"]
    end

    subgraph Services["系统服务与 CLI 工具层 (/etc/init.d & /usr/bin)"]
        Svc["S25timesync (Wi-Fi校时+RTC)<br/>a7-watchdog.sh (崩溃自愈守护) · a7-backup (安全备份恢复)<br/>a7-pkg (应用包管理) · a7-ctl (IPC控制)<br/>a7-doctor (17项健康体检) · a7-ai / a7-ocr / a7-asr"]
    end

    subgraph Kernel["Linux 5.10.160 + RV1106G 硬件层"]
        HW["DRM RGB565 · AXS15206触控 · SC2356 100fps扫描头<br/>RKNPU · RGA · ALSA 16kHz音频 · Wi-Fi · RTC"]
    end

    UserSpace --> SDK --> Services --> Kernel
```

---

## 2. 核心系统组件清单

### 2.1 系统守护与 CLI 工具（`/usr/bin/` & `/etc/init.d/`）
| 组件 | 路径 | 功能说明 |
|------|------|----------|
| 桌面主壳 | `/usr/bin/a7-shell` | 纯 C11 编写（零 `libstdc++` 依赖，~1.3 MiB），集成 MIUIX 桌面、5 栏系统设置中心、唤醒锁屏、通知抽屉、中文拼音输入法、低电量预警与 Unix Socket IPC 服务 |
| 崩溃看门狗 | `/usr/bin/a7-watchdog.sh` | 守护 `a7-shell` 进程，支持 `/tmp/a7os.pause` 安全暂停以执行热更新 |
| 自动校时服务 | `/usr/bin/a7-timesync.sh` + `/etc/init.d/S25timesync` | Wi-Fi 联网后自动通过 NTP / HTTPS-first Date 校时并同步写入 `/dev/rtc0`（POSIX/BusyBox ash 兼容） |
| 安全备份恢复 | `/usr/bin/a7-backup` | 用户数据与配置打包/校验/恢复（默认排除 `ai.conf` 密钥，拒绝符号链接与路径穿越，支持 `--json`） |
| 应用包管理器 | `/usr/bin/a7-pkg` | `.a7pkg`（tar.gz + `app.json`）包管理：`list` / `install` / `remove` / `pack`，含路径穿越校验与 `/usr/share/a7os/apps` 系统应用保护 |
| 系统体检诊断 | `/usr/bin/a7-doctor` | 17 项深度自检（槽位/内存/存储/DRM/触控/扫描头/音频/NPU/字体/TLS 证书/AI 配置权限与安全脱敏/时钟），支持 `--json` 与 `--quiet` |
| IPC 命令行 | `/usr/bin/a7-ctl` | 支持 `info`、`caps`、`storage`、`time-sync`、`clip`、`notify`、`page settings`、`app list/launch/reload`、`screenshot` 等控制指令 |
| AI / OCR / ASR CLI | `/usr/bin/a7-ai`, `a7-ocr`, `a7-asr` | 命令行直调标准 OpenAI API（流式对话/多模态搜题/TTS/连通测试）、NPU OCR 与有道 WebSocket 语音转写 |

### 2.2 纯 C11 算法与存储引擎（`liba7hal.a` + `liba7app.a`）
| 模块 | 头文件 / 实现 | 关键能力 |
|------|---------------|----------|
| 扫描拼接与十行识别 | `include/a7os/scan_session.h` + `src/scan_*.c` | 100fps 异步采集、130px/帧高速模板拼接、多行 10s 续扫窗口、一目十行去重排版、配图自动右下对齐、`libz.so.1` PNG Sub+Deflate 压缩 |
| 标准 OpenAI AI SDK | `include/a7os/ai.h` + `src/ai_parse.c` + `src/hal_ai.c` | `/v1/chat/completions`（SSE 实时流式 + `reasoning_content` + 即时中止 + Vision 自动缩放压缩）、`/v1/models`、`/v1/audio/speech`、Study Bundle 桥接；API Key 走 `0600` 临时文件永不暴露于 `ps` |
| 离线英汉/汉英词典 | `include/a7os/dict.h` + `src/dict_local.c` | 静态 `.rodata` 严格排序词库（1671 词零堆内存占用，O(log N) 0ms 英汉查词 + 离线汉英反查 `a7_dict_search_cn()`）+ 词形还原 + 前缀联想 + `/userdisk/a7os/dict_custom.tsv` |
| 中文拼音输入法引擎 | `include/a7os/pinyin.h` + `src/ime_pinyin.c` | 纯 C11 414 标准音节 / 2,725 常用汉字 / 742 高频词组（~37 KB `.rodata`），支持全拼/简拼/多字切分与下一字联想 |
| 系统剪贴板与通知总线 | `include/a7os/clipboard.h` + `notify.h` | 12 条去重剪贴板与 16 条分级通知（`0600` 原子 JSON 落盘），跨应用与下拉控制中心共享 |
| SM-2 间隔重复引擎 | `include/a7os/srs.h` + `src/srs_sm2.c` | SuperMemo SM-2 记忆调度算法（熟练度/间隔天数/到期队列/连续打卡），原子 JSON 持久化至 `/userdisk/a7os/vocab_srs.json` |
| 科学算式求值引擎 | `include/a7os/calc_eval.h` + `src/calc_eval.c` | 递归下降解析、右结合幂运算、隐式乘法（`2sin(30)` / `3(4+5)`）、13 个科学函数（DEG/RAD）、`ans` 记忆、OCR 数学符号自动清洗 |
| 错题本持久化引擎 | `include/a7os/notes.h` + `src/notes_store.c` | `/userdisk/a7os/notes/*.json` 原子写入（`.tmp` + `rename`）、标签/未掌握筛选、路径穿越防护、一键导入 Study Bundle |
| 全局软键盘 / IME | `include/a7os/ime.h` + `src/ui/ui_kbd.c` | `640×172` 四模式（小写/大写/数符/中文拼音）软键盘弹窗，含候选/联想条、一键剪贴板粘贴、密码脱敏擦除与 `a7_ime_append_text()` 扫描直填 |

### 2.3 第一方原生 LVGL 应用矩阵（`/usr/share/a7os/apps/`，共 9 款）
1. **AI 扫题学习 (`a7-study`)**：旗舰学习中心。压笔多行/十行/数学/配图扫题；英文单词 0ms 离线查词卡片；一键 `AI 讲题` / `翻译` / `总结`（SSE 流式输出 + 思考链开关 + 即时中止）；按住物理语音键直接多轮语音追问；一键存错题/生词；历史扫描浏览与 `/v1/models` 连通测试。
2. **单词记忆 (`a7-vocab`)**：基于 SM-2 算法的间隔重复背词应用，支持今日到期队列翻卡评分（4 档熟练度）、中英文离线双向查词（接入拼音软键盘，含完整 IPA 音标字库）与学习统计面板。
3. **错题与笔记 (`a7-notes`)**：分类筛选（全部/错题/笔记/生词）+ 翻卡主动回忆复习模式 + 关联拼图全屏预览（含 IHDR 尺寸熔断保护）+ 随时压笔扫录与语音口述录入。
4. **科学计算器 (`a7-calc`)**：基础/科学双键盘 + 点击回填历史记录 + 压笔扫描印刷数学算式离线直算。
5. **专注时钟 (`a7-clock`)**：大字桌面时钟（含日期/电量/Wi-Fi/专注常亮防息屏/一键校时）+ 番茄专注钟（4 档预设 + ALSA 双音提示音）+ 10ms 计次秒表。
6. **离线阅读 (`a7-reader`)**：扫描 `/userdisk/books` 等目录的 `.txt`/`.md` 电子书（含内置双语引导书），UTF-8 安全分页、阅读进度持久化、14/18px 字号与深黑/护眼米黄/纸白三主题切换，内置软键盘查词与压笔扫词一键存生词本。
7. **录音笔记 (`a7-recorder`)**：16kHz 16-bit 单声道 ALSA 录音 + 实时 RMS 电平条 + 物理语音键快录 + 录音列表回放 + 一键有道 WS ASR 转文字直存「笔记」。
8. **系统终端 (`a7-term`)**：三标签系统工具箱——快捷命令与自由输入异步终端（15s 超时与进程组强停）、`a7-doctor --json` 图形化 17 项系统体检、`a7-backup` 安全备份校验与二步确认恢复。
9. **扫词语音示例 (`demo-scan-voice`)**：SDK 参考样板应用。

---

## 3. 离线开发、验证与构建流水线

无实机连接时，完整闭环验证全部可在 WSL2 宿主机完成：

```bash
# 1. 宿主机核心算法单元测试（含词典严格排序证明、SM-2、计算器、错题存储、zlib PNG、AI SSE 解析等）
make test

# 1b. AddressSanitizer + LeakSanitizer + UndefinedBehaviorSanitizer 内存安全回归与 16,200 次 Fuzz 压测
make asan-test && make fuzz-test

# 2. 多核 ARMv7-A NEON 交叉编译 + Strip（零 __ctype_b_loc）
make -j$(nproc) strip

# 3. 宿主机无头 LVGL 9.2.2 渲染（32+ 张真实 640×172 PNG：桌面/锁屏/中英文IME/设置中心5栏/全部9款第一方 App）
make -j$(nproc) preview

# 4. 离线构建完整 B 槽 rootfs_b.ext4 镜像（40 MiB staging / 74 ELF / 228 DT_NEEDED 0 缺失 / e2fsck -fn 0 错误）
bash scripts/stage2/build_rootfs_b.sh
```

实机重连后，在 Windows PowerShell 中执行一键增量热更新（自带 B 槽校验与看门狗暂停保护）：

```powershell
powershell -ExecutionPolicy Bypass -File e:\a7kaifa\a7-penos\scripts\deploy_os_v2.ps1
```
