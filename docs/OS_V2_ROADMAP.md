# A7-PenOS v2.3 完整操作系统开发总表与跨窗口接力账本

> **设备目标**：有道词典笔 A7（Rockchip RV1106G 单核 ARMv7-A NEON，uClibc-ng，90.0 MiB RAM / 0 Swap，640×172 RGB565 DRM）
> **当前环境**：无实机连接（全程离线开发、宿主机 TDD 单元测试、宿主机无头 LVGL `640×172` 渲染截图目检、ARMv7 多核交叉编译、离线 `rootfs_b.ext4` 整包构建与 `e2fsck -fn` 校验）
> **绝对安全红线**：严禁修改 A 槽分区（`p1`..`p9`）与触控 Flash；严禁提交原厂闭源二进制；所有 `a7-shell` 与第一方 App 均需控制在 90 MiB 内存红线内。

---

## 进度状态总览（每次完成一项务必同步更新并 git commit）

### Phase 1：系统核心服务、包管理、PNG 压缩与 IPC 扩展
- [x] `rootfs-overlay/usr/bin/a7-timesync.sh` + `S25timesync`（Wi-Fi 联网 NTP/HTTP Date 自动校时并写 `/dev/rtc0`）
- [x] `rootfs-overlay/usr/bin/a7-pkg`（`.a7pkg` 应用包管理：list/install/remove/pack，路径穿越防护与系统应用保护）
- [x] `src/scan_stitch.c`：`a7_scan_save_png_y8()` 接入 `libz.so.1` Sub-Filter + Deflate 压缩（自动降级存储块）
- [x] `tools/a7_ctl.c`：新增 `storage`、`time-sync`、`page settings`
- [x] `src/main.c`：补齐 `sys.storage`、`sys.timesync`、`sys.version` IPC 命令；`Makefile` 更新 `test` 链接 `-ldl` 与新模块

### Phase 2：系统设置中心（`ui_settings.c`）与桌面壳升级（`a7-shell`）
- [x] `src/ui/ui_settings.c`：MIUIX 风格 `640×172` 分类设置中心
  - [x] 显示与省电（息屏超时 30s/60s/180s/永不、动画开关、亮度预设、全局性能悬浮窗开关）
  - [x] 扫描与 AI（多行/十行/数学格式切换、ASR 引擎切换、读取 `/userdata/a7os/ai.conf` 脱敏展示）
  - [x] 应用管理（展示内置+第三方 App、刷新、安全卸载 `/userdisk/a7os/apps/*` 第三方 App）
  - [x] 时间与存储（一键联网校时、`/userdata` & `/userdisk` 容量条、一键清理缓存）
  - [x] 关于本机（A7-PenOS v2.0.0、内核、槽位、SN、硬件能力）
- [x] `src/ui/ui_home.c` & `src/ui/ui_manager.{h,c}`：接入 `UI_PAGE_SETTINGS`、扩展 App 图标映射（`ai`/`book`/`calc`/`clock`/`note`/`music`/`video`）、优化卡片排序

### Phase 3：纯 C 核心算法库（宿主机 100% 单元测试）
- [x] `include/a7os/calc_eval.h` + `src/calc_eval.c`：科学表达式求值引擎（四则/幂/括号/隐式乘法/三角函数/对数/角度弧度制/OCR 公式清洗）
- [x] `include/a7os/notes.h` + `src/notes_store.c`：错题本与笔记持久化引擎（`/userdisk/a7os/notes/` CRUD、标签筛选、搜索、关联扫描 PNG、记忆卡翻面复习状态）
- [x] `include/a7os/dict.h` + `src/dict_local.c`：离线高频内置英汉词典 + 生词本联动（支持扫词毫秒级离线查词 + 词形还原 + 自定义 TSV 词库）

### Phase 4：4 款核心第一方原生 LVGL App（全部基于 `liba7app` + `liba7hal`）
- [x] `apps/a7_study/`（**AI 扫题学习**）：100fps 压笔多行/十行/数学/配图扫描 + 0ms 离线英汉查词 + SSE 流式 AI 讲题/翻译/总结（支持思考链展示与一键中止）+ 语音追问（原生有道 ASR）+ 历史扫描浏览 + 一键存错题/生词本 + AI 连通测试
- [x] `apps/a7_notes/`（**错题与笔记**）：分类筛选（全部/错题/笔记/生词）+ 翻卡复习模式（遮挡答案点按翻面）+ 关联拼图全屏预览 + 压笔扫入/语音录入/删除
- [x] `apps/a7_calc/`（**科学计算器**）：双模式键盘（基础/科学函数）+ 历史记录带 + **压笔扫数学算式离线直算**
- [x] `apps/a7_clock/`（**专注时钟**）：大字桌面时钟（含日期/电量/防息屏）+ 番茄专注钟（25/5、45/10、15/3、1/1，到点 ALSA 提示音）+ 10ms 计次秒表

### Phase 5：高级系统基础设施（在剩余窗口深度完善）
- [x] 全局轻量输入法/软键盘组件封装进 `liba7app.a` 与 `a7-shell`（`include/a7os/ime.h` + `src/ui/ui_kbd.c`，支持小写/大写/数符与扫描输入，并已接入设置中心笔端直改 `ai.conf` 与离线阅读器查词）
- [x] 离线阅读器/单词卡 App `apps/a7_reader/`（支持 `/userdisk` TXT/Markdown 电子书分页阅读、进度记忆、字号调节、三套护眼主题与扫词查义存生词）
- [x] 低功耗电源管理优化（低电量 `<10%`/`<=5%` 非侵入式弹窗预警 + 自动省电降亮度 + IPC 广播）
- [x] 系统诊断与健康自检工具 `/usr/bin/a7-doctor`（17 项深度体检：分区、CA 证书、NPU 模型、字体、音频、扫描头、`ai.conf` 权限安全审计并输出 `--json` 报告）

### Phase 6：离线质量保障（单元测试 + 无头 LVGL `640×172` 渲染截图目检）
- [x] 扩展 `tests/test_core.c` 覆盖所有新增算法模块（`calc_eval`、`notes_store`、`dict_local` 严格字典序数学证明、zlib PNG、`a7-pkg` 沙箱冒烟测试）
- [x] 编写宿主机无头 LVGL `640×172` 渲染校验器（`tests/host_a7app_shim.c` + `tests/host_shell_preview.c`），导出 22 张真实页面与 5 款 App 截图并逐张视觉审查，修复了 3 处 UI/字体细节缺陷并复检全绿

### Phase 7：全量 ARMv7 构建、`rootfs_b.ext4` 整包验证、一键部署脚本与文档
- [x] 多核编译 `make -j$(nproc) strip`，核查全部二进制体积与 0 警告
- [x] 更新 `scripts/stage2/build_rootfs_b.sh` 纳入 `a7-ai`、`a7-pkg`、`a7-timesync.sh`、`a7-doctor`、`S25timesync` 与全部 6 款第一方 App，离线生成 `build/stage2/rootfs_b.ext4`（34 MiB staging）并通过 65 ELF / 200 `DT_NEEDED` 0 缺失 + `e2fsck -fn` 校验
- [x] 编写 `scripts/deploy_os_v2.ps1`（实机连上后一键增量热更新全系统，自动 B 槽安全校验与 `/tmp/a7os.pause` 守护暂停）
- [x] 编写 `docs/OS_ARCHITECTURE_V2.md` 并更新 `README.md`

---

## v2.1 深度演进与全系统加固（Phase 8–12）

### Phase 8：SM-2 间隔重复记忆算法 + 「单词记忆」原生 App（`a7-vocab`）
- [x] `include/a7os/srs.h` + `src/srs_sm2.c`：纯 C11 SuperMemo SM-2 记忆调度引擎（熟练度/间隔天数/到期队列/连续打卡天数，原子 JSON 持久化至 `/userdisk/a7os/vocab_srs.json`）
- [x] `apps/a7_vocab/`（**单词记忆**）：今日待复习卡片（点按翻面 + 4 档熟练度评分）+ 离线词典前缀搜索（接入 `a7_ime_open()`）+ 学习统计面板

### Phase 9：课堂录音与一键转写笔记 App（`a7-recorder`）
- [x] `apps/a7_recorder/`（**录音笔记**）：16kHz ALSA 录音 + 实时 RMS 电平条 + 物理语音键快录 + 录音文件列表回放 + 一键有道 WS ASR 转文字直存错题/笔记

### Phase 10：HyperOS 唤醒锁屏、电源模式与桌面视觉打磨
- [x] `src/ui/ui_lockscreen.h` + `src/ui/ui_lockscreen.c`：可选唤醒锁屏覆盖层（大字时钟、日期星期、电量、Wi-Fi 徽章、一键解锁，已无头 `640×172` 目检清零重叠）
- [x] `src/ui/ui_settings.c` & `src/ui/ui_home.c`：新增锁屏开关、一键省电模式、笔端软键盘直改 `ai.conf`（0600 落盘）及完整 8 应用图标映射

### Phase 11：ASan/UBSan 内存安全验证与全仓深度审计加固
- [x] `Makefile` 新增 `asan-test` 目标（`-fsanitize=address,undefined`），全套核心单测 0 内存泄漏 / 0 越界 / 0 未定义行为
- [x] 全仓 22 项深度安全与内存审计完成，**第一批 Critical/High 已修复**：
  - [x] `ui_anim.c` Toast 隐藏双释放（`lv_anim_set_user_data(a, NULL)`）
  - [x] `sys_files.c` PNG 解码 IHDR 尺寸熔断（防 90 MiB OOM）
  - [x] `hal_ai.c` 32 位整数溢出 & TTS JSON 缓冲边界
  - [x] `font_ft_fallback.c` FreeType 像素格式与 pitch 边界校验
  - [x] `a7_study` 语音追问采帧（`a7_audio_rec_step`）、LED 亮度 255、线程退出 `_exit` 防护
  - [x] `a7-pkg` 严格 `app_id` 正则、拒绝 tar 符号链接/设备文件、限制 `chmod` 仅在 `$dst/*`
  - [x] `main.c` & `ui_settings.c` 双 fork 防僵尸进程 & `kv_set_val` CR/LF 清洗 + `0600` 创建
- [x] **Window 2 审计加固项已全部修复**：
  - [x] 消除大栈帧（`scan_session.c` `doc_lines[64]`/`esc_*[8192]`、`a7_recorder` `all[256]`、`app_runner.c` `sys_apps/usr_apps/list/json_buf`、`sys_files.c` `buf[16384]` 全部改为堆分配）
  - [x] 补齐 `apps/a7_notes/main.c` PNG 解码前 IHDR 尺寸熔断、`tools/a7_ocr_cli.c` + `demo_scan_voice` / `a7_notes` / `a7_reader` / `a7_calc` / `a7_clock` / `a7_recorder` 退出安全 `_exit` 与跨线程 busy 标志加锁
  - [x] `asr_youdao_ws.c` TLS 主机名校验 (`SSL_set1_host`) + 禁静默降级 `SSL_VERIFY_NONE`；`hal_audio.c` / `asr_youdao_ws.c` WAV chunk 32 位 `fseek` 溢出防护
  - [x] `hal_ocr.c` & `hal_asr.c` 云端 `curl` API Key 改为 `0600` 临时 `-K` 文件（同 `hal_ai.c`）；`scan_math.c` 递归深度上限；`hal_ai.c` `mkstemp` + `strdup` 判空；`sys_wifi.c` SSID/PSK 引号转义；`pthread_once` 保护 `libz` 懒加载；`a7-timesync.sh` 优先 HTTPS 校时

### Phase 12：Window 2 终极抛光、字体全字库重生成、`rootfs_b.ext4` 终版构建与交付
- [x] 更新 `scripts/gen_fonts.py` 引入 `DejaVuSans.ttf` fallback 补充 v2.1 新增 UI 汉字、27 个 IPA 音标与数学符号，排除 `dict_local.c` 大词表以控 `a7-shell` 体积（`font_cn_14/18`: 1933 字 / 449.1 KiB <= 500 KB；`font_cn_full_18`: 6978 字含全量词典生僻字与完整 IPA）并重生成全部字库
- [x] 重跑全量 8 款第一方 App + 锁屏 + IME 无头 `640×172` PNG 目检（28 张截图），修复 `a7-recorder` 实心圆点录音图标与空态 14px 提示、`a7-notes` / `a7-study` 空态提示排版、`a7-vocab` 列表滚动条遮挡 `已收`、`ui_settings.c` 行右边距与 `v2.1.0` 版本号并复检全绿
- [x] 全量通过 `make test && make asan-test && bash scripts/stage2/build_rootfs_b.sh` 产出最终 8 应用 `rootfs_b.ext4`（39 MiB staging / 527 条目，65 ELF / 200 `DT_NEEDED` 0 缺失，`e2fsck -fn` 0 错误）并更新全部文档

### Phase 13：全仓零警告、大栈帧消减、解析器与守护脚本深度加固
- [x] 堆化 `asr_youdao_ws.c`、`hal_ai.c`、`hal_ocr.c`、`hal_asr.c`、`notes_store.c`、`tools/a7_doctor.c`、`apps/a7_study`、`apps/a7_recorder`、`apps/demo_scan_voice` 大栈帧，并复用 `sys_hw_snapshot` 4 KiB 缓冲；清零全仓最后一个 `-Wcomment` 编译警告（`src/sys_hw.c:619`）与所有 `-Wformat-truncation` 警告
- [x] `scripts/stage2/build_rootfs_b.sh` 排除 `*-gdb.py` 冗余调试脚本（526 条目）并将构建日志与 `main.c` / `a7_doctor.c` 版本号统一对齐至 `v2.1.0`
- [x] 加固 `sys_ipc_parse.c`（`\uXXXX`/代理对、`ERANGE` 截断、尾部垃圾拒绝、布尔/null 分隔符、嵌套跳过限深）、`notes_store.c`（`fsync`、`UINT64_MAX` 饱和、原子序号、UTF-8 截断保护）、`srs_sm2.c`（`fread` 完整性与 `NaN` 钳制）、`ai_parse.c`（`temperature`/`max_tokens` 校验）、`ocr_parse.c`/`asr_parse.c`（防转义键误匹配）
- [x] 加固 `S90a7-shell` / `a7-watchdog.sh`（PID 数值校验防误杀、`a7-shell`/`dropbear` 精确进程匹配）与 `a7-pkg`（`^\.\.$`、`-type f`、禁止 `..` 与自包含打包、单行 JSON 提取）
- [x] 新增 `test_v6_security_and_edge_cases()` 与 `test_v7_ipc_storage_and_parsers()` 覆盖全部边界用例与 ASan/UBSan 泄漏校验

### Phase 14：全仓安全性终检、Wi-Fi 写放大修复与临时缓存清理完善
- [x] 全仓静态与 ELF 终检确认：`a7-shell` 仅依赖 `libdrm.so.2` + `libc.so.0`、15 个 ARMv7 二进制 `__ctype_b_loc` 为 0、壳体字库 `.rodata` 为 448.5 KiB（<= 500 KB）、零 `system`/`popen`/`gets`/`mktemp` 调用
- [x] `src/sys_wifi.c`：`handle_scan()` 栈数组 `aps[A7_WIFI_MAX_APS]` 堆化（消除 3.7 KiB 栈帧）；`handle_connect()` 仅在连接成功后调用 `save_config`（失败时自动 `remove_network`），避免错误密码污染配置与多余 Flash 擦写
- [x] `src/hal_display.c`：收紧 `drmModePageFlip` `EBUSY` 重试条件为 `rc == -EBUSY || (rc == -1 && errno == EBUSY)`，避免受陈旧 `errno` 干扰
- [x] `src/ui/ui_settings.c` 与 `a7-watchdog.sh` 补齐 v2.1 全部语音/OCR 临时文件清理列表；`apps/a7_study/app.json` 补齐 `api_version` 与 `author` 字段对齐其余 7 款应用

### Phase 15：扫描数学递归栈消减、PNG/PGM 原子落盘与 32 位溢出防护
- [x] `src/scan_math.c`：`convert_math_span_to_latex`、`a7_scan_math_to_latex` 与 `a7_scan_format_line` 改为堆分配临时缓冲，消除 16 层递归下最高 ~18 KiB 栈放大
- [x] `src/scan_stitch.c`：`a7_scan_save_png_y8()` 与 `a7_scan_save_pgm_y8()` 补齐 `uint64_t` 乘法防 32 位溢出校验、维度上限（`<=8192`）与 `.tmp` + `fsync` + `rename` 原子落盘
- [x] `tests/test_core.c`：补充 PNG/PGM 溢出拦截、PNG 签名/IHDR 校验与十行重叠行合并去重用例

### Phase 16：HAL/IPC 健壮性与锁屏 UTF-8 截断修复
- [x] `src/hal_audio.c`：`a7_audio_rec_start()` 失败路径自动 `unlink` 避免残留 44B 空 WAV；`a7_audio_rec_stop()` 钳制 `data_bytes <= 0xFFFFFFD0` 防 RIFF 头 32 位回绕
- [x] `src/hal_scanner.c`：`release_mcu_bridge_once()` 改用 `pthread_once` 消除理论竞态；`a7_scanner_save_pgm()` 失败路径自动清理残留文件
- [x] `src/sys_ipc.c`：`bind()` 前校验 `sun_path` 长度防静默截断
- [x] `src/ui/ui_lockscreen.c`：Wi-Fi 名称改用 `LV_LABEL_LONG_DOT` 自动按字形边界省略，避免中文 SSID 被 `%.24s` 截断成乱码

### Phase 17：OCR 栈清减、锁屏返回键拦截、Wi-Fi 密码内存清理与预览对齐
- [x] `src/hal_ocr.c`：`recognize_file_external()` 与 `a7_ocr_scan_finish()` 堆化 `resp[4096]` 与 `a7_ocr_result_t tl`（消除两处 >4 KiB 栈帧）
- [x] `src/ui/ui_manager.c`：`ui_manager_on_back()` 在锁屏可见时拦截返回手势，防止锁屏下误切页
- [x] `src/ui/ui_wifi.c`：关闭密码弹窗时立即清空密码框文本缓冲；`tests/host_shell_preview.c` 顶栏版本号对齐至 `v2.1`

### Phase 18：IPC/CLI 转义、文件安全、JSON 严格解析、原子落盘与守护 PID 校验
- [x] `src/a7_ipc_client.c` & `tools/a7_ctl.c`：校验 `sun_path` 长度、`EINTR` 安全循环 `write()`，并拒绝截断超长 `raw` JSON
- [x] `src/sys_files.c`：改用路径段级 `files_path_has_dotdot()`（放行合法文件名 `a..b.txt` 并继续拦截 `..` 穿越）；`load_bmp_thumb()` 防 `INT32_MIN` 取负 UB 与偏移越界，缩略图统一 `<=2M` 像素上限
- [x] `src/sys_hw_parse.c`：`json_skip_value()` 补齐布尔/null 分隔符校验，拒绝孤立 UTF-16 代理项及 `api_version` 溢出
- [x] `src/scan_session.c`：堆化 `a7_scan_session_end_stroke()` 的 `a7_ocr_result_t`（减 ~4.4 KiB 栈），`figure_gap_ms` 补齐 `<=15000` 上限，`a7_study_payload_export()` 改用 `.tmp`+`fsync`+`rename` 原子写并转义 `session_id`
- [x] `tools/a7_ai_cli.c` / `a7_asr_cli.c` / `a7_ocr_cli.c`：全面补齐 JSON 字符串转义、堆化 `a7_asr_cli` 4 KiB 缓冲与 `a7_ai_cli` 模型列表、`--record` 时长钳制、`--capture` 临时 PGM 自动清理
- [x] `rootfs-overlay/etc/init.d/S15usb-adb` & `S95watchdog`：补齐 `kill` 前纯数字且 `>1` 的 PID 校验
- [x] `tests/test_core.c`：新增 `test_v8_hardening_and_lifecycle()` 覆盖路径段校验、恶意 BMP、`app.json` 边界、自定义 TSV 词典、`scan_session` 生命周期与原子导出、算式清洗及截断 `\x` 转义

### Phase 19：全系统热路径栈清减（>4 KiB）、配置原子落盘、敏感内存擦除与 App 边界修复
- [x] `src/a7_app_shade.c` & `src/ui/ui_shade.c`：避免截屏路径为 `/tmp/a7_capture.ppm` 时重复抓取帧缓冲
- [x] `src/ui/ui_shade.c` / `ui_music_float.c` / `ui_control_center.c`：堆化 `a7_playerd_pub_t` 与 `a7_cc_media_state_t`（消除三处 5.4~5.6 KiB 栈帧）；`a7_cc_read_volume()` 校验 `endp != buf` 防误判 0 音量、`localtime_r` 清零检查、进度条乘法钳制防溢出
- [x] `src/ui/ui_settings.c` & `src/hal_ai.c`：`kv_set_val()` 与 `a7_ai_config_save()` 改用 `.tmp`+`EINTR` 循环写+`fsync`+`rename` 原子落盘（保持 `ai.conf` `0600` 权限）；`a7_ai_config_load()` 堆化 4 KiB 读缓冲；`a7_ai_tts_to_file()` 转义 `model`/`voice`/`format`
- [x] `src/ui/ui_kbd.c`：密码模式下销毁弹窗前用 `volatile` 指针擦除明文输入与显示缓冲
- [x] `apps/a7_notes`：`del_modal_title` 改用 `%s` 配合 `LV_LABEL_LONG_DOT` 修复中文标题 `%.28s` 截断乱码；PGM 头部解析防 `uint32_t` 溢出；`asr_worker` 堆化清零
- [x] `apps/a7_calc` / `a7_reader` / `demo_scan_voice`：全面堆化热路径 `on_app_tick()` 与后台线程 `a7_ocr_result_t`/`a7_asr_result_t`/`chunk[4096]`（消除 `demo_scan_voice` 6.6 KiB 等全部 >4 KiB 栈帧）；`a7_reader` 补齐 `r_parse_u64()` 与 `fseek` 溢出保护；`tools/a7_doctor.c` 注释对齐 `v2.1`

### Phase 20：`hal_ai` 零警告修复、最后 >4 KiB 栈帧清零、清单与文档版本统一
- [x] `src/hal_ai.c`：补齐 `#include "sys_ipc_parse.h"` 清零 `a7_json_escape` 隐式声明警告；堆化 `a7_ai_chat_complete()` 的 `local_cfg` 与 `rbuf[2048]`（消除全系统非 CLI 二进制最后一处 >4 KiB 栈帧）
- [x] `apps/{a7_calc,a7_clock,a7_notes,a7_reader,a7_study}/app.json`：统一 `"version"` 至 `"2.1.0"`；`README.md` 与 `docs/OS_V2_ROADMAP.md` 标题/链接统一对齐 `v2.1`

### Phase 21：全局非 `main` >4 KiB 栈清零、深度模块审计修复与 `test_v9` 闭环测试
- [x] `apps/a7_study/main.c` & `src/sys_hw.c`：堆化 `single_ocr_worker()`（4,336 B）、`on_hist_row_click()`（4,392 B）与 `sys_hw_snapshot()` 的 `scratch[4096]`（4,360 B），全系统非 `main` 函数栈帧全部降至 `<4 KiB`
- [x] `src/hal_ai.c`：`prepare_image_data_uri()` PGM 头部解析防溢出；`a7_ai_chat_complete()` 在 `rbuf` 分配失败时安全回收子进程并返回明确 OOM 错误；`a7_ai_tts_to_file()` 按转义缓冲实际容量计算并补齐 `\t` 转义与 `0x7F` 过滤
- [x] `src/hal_ocr.c`：`read_pgm_file()` 改用无溢出逐位数字解析并钳制 `maxval <= 65535`；`a7_ocr_config_save()` 改用 `.tmp`+`fsync`+`rename` 原子落盘（保持 `0600` 权限）
- [x] `src/ocr_stitch_bridge.cpp`、`src/asr_youdao_ws.c`、`src/fonts/font_ft_fallback.c`：修复两次调用 `dlerror()` 清空错误信息；`rand_bytes()` 补齐 `EINTR` 重试与兜底伪随机填充防未初始化；FreeType fallback 校验 `gw/gh <= 64` 并保护 `gw==0` 时的 `memcpy(NULL, ..., 0)` UB
- [x] `apps/a7_vocab/main.c` & `apps/a7_reader/main.c`：缓存释义与生词保存时裁剪尾部残缺 UTF-8 多字节序列
- [x] `tools/a7_doctor.c` & `tools/lan_asr_server.py`：`json_skip_val()` 补齐布尔/`null` 分隔符校验；局域网 ASR 服务补齐 `Content-Length` 异常处理、32 MiB 上限与 `wave.Error` 保护
- [x] `tests/test_core.c`：新增 `test_v9_edge_cases_and_roundtrips()` 覆盖 AI/OCR 配置解析边界、科学计算器错误/优先级/`ans` 边界、扫题包导入错题本完整闭环、SM-2 重置/连续天数与词典热重载

### Phase 22：Wi-Fi 密码擦除、RFC 1918 严格校验、SRS/AI 解析钳制与构建终检补强
- [x] `src/sys_wifi.c`：在拷贝与连接完成后用 `volatile` 指针擦除 `req_psk` / `psk` / `quoted_psk` 明文密码缓冲
- [x] `src/sys_prefs.c` & `src/hal_scanner.c`：`a7_prefs_load()` 补齐空指针保护，`a7_prefs_save()` 与 `a7_scanner_set_led()` 改用 `EINTR` 安全循环写并在 `rename` 失败时清理 `.tmp`
- [x] `src/srs_sm2.c`：JSON 字符串解析补齐 UTF-16 代理对合并并拒绝孤立代理项；`interval_days` 钳制 `<=3650` 防异常存档浮点转整型溢出 UB，计数钳制至 `UINT32_MAX`
- [x] `src/ai_parse.c` & `tools/a7_doctor.c`：收紧 `172.` 内网判断为标准 RFC 1918 `172.16.0.0/12`；`ai_parse.c` 忽略孤立 UTF-16 代理项并校验 `json_val_to_int()` 的 `ERANGE`/`INT_MIN..INT_MAX`
- [x] `scripts/stage2/build_rootfs_b.sh`：最终 `DT_NEEDED` 严格校验覆盖 `/usr/share/a7os/apps` 全部内置应用
- [x] `tests/test_core.c`：新增 `test_v10_rfc1918_srs_clamp_and_prefs_edges()` 覆盖 `172.16/12` 边界、UTF-16 代理对/孤立项、SRS 异常值钳制与 `prefs` 边界

### Phase 23：全仓库收尾审计（IPC 代理项对齐、核心算子复核与文档数据同步）
- [x] `src/sys_ipc_parse.c`：`parse_jstr()` 对齐全仓库 UTF-16 规则，忽略孤立高低代理项
- [x] 复核 `src/scan_math.c`、`src/scan_stitch.c`、`src/scan_tenline.c`、`src/sys_wifi_parse.c`、`src/a7_playerd_ctl.c`、`src/sys_ipc.c`、`src/sys_log.c`、`src/hal_display.c`、`src/hal_input.c`、`src/hal_gesture.c`、`src/hal_audio.c` 与 `tools/a7_boot_key.c`（确认原子写、边界校验与信号安全均就绪）
- [x] `README.md`：同步 Slot B 镜像 `DT_NEEDED` 终检统计为 `73 ELF, 226 DT_NEEDED 0 missing`

---

## v2.2 系统核心体验跃升（Phase 24：中文拼音输入法、剪贴板/通知总线、系统终端与 16,200 次 ASan Fuzz）

### Phase 24：A7-PenOS v2.2 完整系统能力补齐
- [x] **纯 C11 中文拼音输入法引擎**（`include/a7os/pinyin.h` + `src/ime_pinyin.c`）：414 标准普通话音节（严格字典序二分）、2,725 常用汉字、742 高频 2–4 字词组、5 级候选排序（整词/首字母缩写/全音节/前缀音节/最长前导音节）与零重复表下一字联想，ARM 体积仅 ~37 KB `.rodata`
- [x] **全局软键盘升级中文拼音与剪贴板粘贴**（`src/ui/ui_kbd.c`）：新增第 4 模式「拼音」（顶部 26px 横滑候选/联想条 + 一键 `拼`/`abc`/`123` 切换 + 顶栏 `粘贴` 按钮），候选条与实时输入预览使用 `&a7_font_ft_14` 全字库回退（无头 `640×172` 目检 0 豆腐块、0 折行）
- [x] **系统剪贴板与全局通知总线**（`include/a7os/clipboard.h` + `src/sys_clipboard.c`、`include/a7os/notify.h` + `src/sys_notify.c`）：12 条历史去重剪贴板与 16 条分级通知（INFO/WARN/ERR），均采用 `mkstemp` + `fchmod(0600)` + `fsync` + `rename` 原子持久化；接入下拉控制中心「通知」抽屉（含未读角标与一键清空）、低电量告警推送及 `a7-ctl clip` / `a7-ctl notify` IPC 命令
- [x] **离线汉英反查**（`a7_dict_search_cn()` in `src/dict_local.c` + `apps/a7_vocab/main.c`）：输入中文（配合拼音键盘）毫秒级离线反查英文单词，按词条精确度排序去重
- [x] **第 9 款第一方原生 App：`apps/a7_term/`（系统终端与体检备份）** + `/usr/bin/a7-backup`：三标签（终端快捷命令与自由输入 / `a7-doctor --json` 图形体检 / 安全不含密钥备份校验与二步确认恢复），同步完成 16 个 BusyBox `ash` 脚本 POSIX 体检并修复 `a7-timesync.sh` 两处 GNU `sed`/`awk` 移植性隐患
- [x] **16,200 次确定性 ASan/UBSan Fuzz 压测套件**（`tests/test_fuzz.c` + `make fuzz-test`）：覆盖全系统 16 个解析与存储模块，实战捕获并彻底修复了 `src/scan_math.c` `utf8_next()` 遇到超长 UTF-8 编码（`0xC1 0xA1`）触发的真实死循环缺陷
- [x] **9 应用终版 `rootfs_b.ext4` 校验**：`a7-shell` 保持纯 C11 零 `libstdc++`（1.3 MiB，仅依赖 `libdrm.so.2` + `libc.so.0`），74 ELF / 228 `DT_NEEDED` 0 缺失，40 MiB Staging，`e2fsck -fn` 0 错误

---

## v2.3 跨应用深度融合、全仓 `<4 KiB` 栈帧清零与 B 槽真机全链路实测（Phase 25）

### Phase 25：A7-PenOS v2.3 联机实测与终极抛光
- [x] **跨应用系统剪贴板与通知联动**：`a7-study`、`a7-calc`、`a7-vocab`、`a7-notes`、`a7-recorder`、`a7-term` 全部接入一键 `a7_clip_set()` 复制与 toast 反馈；`a7-clock` 番茄钟完成、`a7-recorder` 语音转写完成、`a7-term` 系统备份完成及 `a7-timesync.sh` 校时完成全部接入 `a7_notify_push()` / `a7-ctl notify push`
- [x] **文件管理与 Wi-Fi 拼音输入法深度融合**（`src/ui/ui_files.c`、`src/ui/ui_wifi.c`）：文件重命名与 TXT 编辑器接入 `a7_ime_open()` 中文拼音输入与 `&a7_font_ft_14` 全字库渲染，长按菜单新增「复制路径」、编辑器新增「复制文本」；Wi-Fi 密码弹窗新增剪贴板粘贴与安全擦除
- [x] **全仓自研 C 代码 `-Wframe-larger-than=4096` 零警告**：堆化 `src/main.c`、`tools/a7_doctor.c`、`tools/a7_ocr_cli.c` 最后 5 处 `>4 KiB` 栈帧，全系统 0 警告编译
- [x] **B 槽真机端到端实测与机端专属 Bug 根治**：
  - [x] 修复 `scripts/deploy_os_v2.ps1` 在 PowerShell `$ErrorActionPreference = "Stop"` 下误将 `adb` 守护启动 stderr 判为异常的问题，热部署 9 应用与全部服务至真实 B 槽设备成功
  - [x] 真机 `/usr/bin/a7-doctor v2.3.0` 体检 **16 OK / 0 FAIL / 1 WARN**（仅未填 `ai.conf` 密钥），桌面待机 CPU **1%**，可用内存 **74.9 MiB / 90.0 MiB**，`a7-term` / `a7-study` 运行中剩余内存 **73.7 / 72.8 MiB**
  - [x] 实测捕获并根治 `apps/a7_term/app.json` 绝对路径不一致导致启动器漏扫的问题（实机 `a7-ctl app list` 与 `a7-pkg list` 完整识别 11 款应用 = 9 系统 + 2 用户）
  - [x] 实测捕获并根治机端 BusyBox `tar` 未编译 `-z` 选项的问题：`a7-backup`、`a7-pkg` 与 `apps/a7_term/main.c` 全面改用 `tar -cf - | gzip -c` 与 `gzip -dc | tar -tf/-xf -`，真机 `a7-backup create/verify/list` 与 `a7-timesync.sh --once` 全部实测通过
  - [x] 修复 `apps/a7_vocab/main.c` 查词详情页单词被 flex 压缩为 `...` 的视觉细节并复检全绿
