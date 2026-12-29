# A7-PenOS v2.0 完整操作系统开发总表与跨窗口接力账本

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
