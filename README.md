# A7-PenOS

Clean-room, ultra-lightweight **LVGL 9 + minimal uClibc dual-boot OS** for the **Youdao Dictionary Pen A7** (`Y09` / Rockchip `RV1106G`, single-core ARM Cortex-A7, 128 MiB DDR / 90.6 MiB Linux-visible RAM, 172×640 RGB display rotated 270° to 640×172).

## Key Goals

- **Zero legacy baggage**: Built from scratch in clean C11 + official LVGL v9.2.2, using the Bootlin `armv7-eabihf--uclibc` (GCC 10.3.0) toolchain and stock 4.13.2 runtime libraries.
- **Two-stage safe rollout**:
  - **Stage 1**: Non-destructive deployment under `/userdisk/a7os/` (safely stops stock `guardian_run /usr/bin/runDictPen` and `/usr/bin/miniapp` to avoid display contention and `app_crash_count` resets; one-tap restore to stock).
  - **Stage 2**: Minimal uClibc `ext4` rootfs flashed strictly to the idle **B slot (`rootfs_b` / `mmcblk0p10`)**, preserving stock A slot (`boot_a` / `rootfs_a`) untouched and using A/B `tries_remaining` automatic rollback for brick protection.
- **v1 Features**:
  - 640×172 horizontal LVGL 9 desktop shell (`a7-shell`, direct DRM RGB565 + evdev)
  - Live system monitor (CPU, RAM/Swap, battery, SoC temp, Wi-Fi IP)
  - Hardware quick controls (brightness, ALSA volume, Wi-Fi/ADB/SSH toggles, power-key sleep/wake)
  - Graphical Wi-Fi manager (`wpa_cli` scan + compact 640×146 keyboard, shared `/userdata/cfg/wpa_supplicant.conf`)
  - Built-in Dropbear SSH wireless debugging alongside USB ADB
  - Open external native app launcher (`/userdisk/a7os/apps/*/app.json`)
  - One-tap switch back to Stock A-slot

## Documentation

- Design Specification: [docs/superpowers/specs/2026-12-23-a7-lvgl-dualboot-design.md](docs/superpowers/specs/2026-12-23-a7-lvgl-dualboot-design.md)
- Implementation Plan: [docs/superpowers/plans/2026-12-23-a7-lvgl-dualboot-plan.md](docs/superpowers/plans/2026-12-23-a7-lvgl-dualboot-plan.md)
