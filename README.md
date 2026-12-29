# A7-PenOS v2.0

Clean-room, ultra-lightweight **LVGL 9.2.2 + minimal uClibc dual-boot OS** for the **Youdao Dictionary Pen A7** (`Y09` / Rockchip `RV1106G`, single-core ARM Cortex-A7 NEON, 90.0 MiB Linux-visible RAM / 0 Swap, 640×172 RGB565 DRM display).

## Core Architecture & Safety

- **Zero legacy baggage**: Pure C11 desktop shell (`a7-shell`, ~1.2 MiB, zero `libstdc++` dependency) + official LVGL v9.2.2 + decoupled static SDKs (`liba7app.a` & `liba7hal.a`).
- **Two-stage brick-safe dual-boot**:
  - **Slot A (`p1`..`p9`)**: Untouched Stock Youdao firmware (preserved as safe fallback).
  - **Slot B (`rootfs_b` / `mmcblk0p10`)**: Independent minimal uClibc `ext4` rootfs built cleanly from a strict whitelist (`scripts/stage2/build_rootfs_b.sh`), verified via transitive ELF `DT_NEEDED` closure and `e2fsck -fn`.

## v2.0 Operating System Features

### Desktop Shell & Core System Services
- **MIUIX Dark `640×172` Desktop (`a7-shell`)**: Unified top-edge pull-down control center everywhere, global left/right edge back gesture, real-time CPU + RKNPU performance overlay, low-battery (`<10%` / `<=5%`) smart dimming alerts, and full file manager (preview images/audio, edit TXT).
- **5-Tab System Settings Center (`ui_settings.c`)**: Display & power (auto-sleep, animations, brightness), Scan & AI (persistent `ocr.conf`/`asr.conf` + **on-device soft-keyboard editor for `/userdata/a7os/ai.conf` with `0600` permissions**), App Manager (list/refresh/uninstall third-party apps), Time & Storage (one-tap NTP/HTTP sync + `/userdata` & `/userdisk` meters + cache cleanup), and About Device.
- **System Daemons & CLIs**:
  - `S25timesync` + `/usr/bin/a7-timesync.sh`: Auto Wi-Fi NTP/HTTP-Date clock sync + `/dev/rtc0` write.
  - `/usr/bin/a7-pkg`: `.a7pkg` app package manager (`list` / `install` / `remove` / `pack`) with path-traversal and system-app protection.
  - `/usr/bin/a7-doctor`: 17-point OS health & security self-check (`--json` & `--quiet`).
  - `/usr/bin/a7-ctl`, `/usr/bin/a7-ai`, `/usr/bin/a7-ocr`, `/usr/bin/a7-asr`, `/usr/bin/a7-watchdog.sh`.

### First-Party Native LVGL App Suite (`/usr/share/a7os/apps/`)
1. **AI 扫题学习 (`a7-study`)**: 100fps multi-line / ten-line ("一目十行") / math / diagram stitching + **0ms built-in offline English-Chinese dictionary** (with irregular & regular stemming) + standard OpenAI SSE streaming tutor (Vision + reasoning toggle + instant cancel) + physical Voice-key Youdao WS ASR multi-turn follow-up + scan history & 1-tap Mistake Book export.
2. **错题与笔记 (`a7-notes`)**: Tag filtering (`全部`/`错题`/`笔记`/`生词`), active-recall flashcard review mode, linked stitched-PNG fullscreen viewer, and instant pen-scan / voice dictation capture.
3. **科学计算器 (`a7-calc`)**: Basic + Scientific keypads (`DEG`/`RAD`, 13 functions, implicit multiplication, history recall) + **physical pen-tip scan-to-calculate**.
4. **专注时钟 (`a7-clock`)**: Large-digit desk clock (keep-awake toggle, one-tap time sync) + Pomodoro focus timer (4 presets + ALSA chime) + 10ms lap stopwatch.
5. **离线阅读 (`a7-reader`)**: Paginated UTF-8 `.txt`/`.md` e-book reader with per-book progress memory, 3 eye-care themes, font size toggle, and instant soft-keyboard / pen-scan word lookup to wordbook.
6. **扫词语音示例 (`demo-scan-voice`)**: Reference SDK application.

## Offline Build & Verification (WSL2)

```bash
make test                                 # Host C11 core unit tests (calc, notes, dict, AI SSE, stitching, zlib PNG)
make -j$(nproc) strip                     # Multi-core ARMv7-A NEON cross-build & strip (0 warnings)
make -j$(nproc) preview                   # Host headless LVGL 9.2.2 640x172 PNG visual verification
bash scripts/stage2/build_rootfs_b.sh     # Offline Slot B rootfs_b.ext4 assembly + ELF closure + e2fsck -fn
```

Incremental ADB deploy (Slot B only, auto-pauses watchdog and runs `a7-doctor`):

```powershell
powershell -ExecutionPolicy Bypass -File scripts/deploy_os_v2.ps1
```

## Documentation

- v2.0 Architecture & Developer Guide: [docs/OS_ARCHITECTURE_V2.md](docs/OS_ARCHITECTURE_V2.md)
- OpenAI-Compatible AI SDK Guide: [docs/AI_SDK.md](docs/AI_SDK.md)
- v2.0 Roadmap & Verification Ledger: [docs/OS_V2_ROADMAP.md](docs/OS_V2_ROADMAP.md)
- Original Design Specification: [docs/superpowers/specs/2026-12-23-a7-lvgl-dualboot-design.md](docs/superpowers/specs/2026-12-23-a7-lvgl-dualboot-design.md)
