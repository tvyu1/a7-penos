<#
.SYNOPSIS
    Deploy Voice+Power combo-boot hook (Stock A) and B-slot auto-default-A updates to A7.
.DESCRIPTION
    - Installs /userdisk/a7os/bin/a7-boot-key and /userdisk/skip_re/skip_login.sh (LF normalized)
      for Stock A's built-in /etc/init.d/S99_run_test_scripts hook.
    - Updates Slot B (/usr/bin/a7-shell and /etc/init.d/S85default-slot-a), either by mounting
      idle /dev/mmcblk0p10 when booted on Slot A, or directly when booted on Slot B.
    - NEVER touches meta, env, idblock, uboot, boot_a, boot_b, recovery, or rootfs_a.
#>
param(
    [string]$Serial = ""
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($Serial)) {
    $devs = @(& adb devices | Select-String -Pattern '^(\S+)\s+device$' | ForEach-Object { $_.Matches[0].Groups[1].Value })
    if ($devs.Count -eq 0) { throw "未检测到已授权的 ADB 设备，请确认 USB 调试已开启并连接电脑。" }
    if ($devs.Count -gt 1) { throw "检测到多台 ADB 设备 ($($devs -join ', '))，请使用 -Serial 指定目标设备序列号。" }
    $Serial = $devs[0]
    Write-Host "自动选择 ADB 设备: $Serial" -ForegroundColor Cyan
}
$RepoRoot = Resolve-Path (Join-Path $PSScriptRoot "..\..")

$ShellBin   = Join-Path $RepoRoot "build\arm\a7-shell"
$BootKeyBin = Join-Path $RepoRoot "build\arm\a7-boot-key"
$SkipLogin  = Join-Path $RepoRoot "scripts\stage2\skip_login.sh"
$S85Script  = Join-Path $RepoRoot "rootfs-overlay\etc\init.d\S85default-slot-a"

foreach ($f in @($ShellBin, $BootKeyBin, $SkipLogin, $S85Script)) {
    if (-not (Test-Path $f)) {
        throw "Missing required artifact: $f"
    }
}

$state = (& adb -s $Serial get-state).Trim()
if ($state -ne "device") {
    throw "ADB device $Serial not ready (state=$state)"
}

# Normalize LF copies to temp files so Windows CRLF never reaches Linux scripts
$tmpDir = Join-Path $env:TEMP "a7_combo_deploy"
New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null
$lfSkip = Join-Path $tmpDir "skip_login.sh"
$lfS85  = Join-Path $tmpDir "S85default-slot-a"
[System.IO.File]::WriteAllText($lfSkip, ([System.IO.File]::ReadAllText($SkipLogin) -replace "`r`n", "`n"), (New-Object System.Text.UTF8Encoding($false)))
[System.IO.File]::WriteAllText($lfS85,  ([System.IO.File]::ReadAllText($S85Script) -replace "`r`n", "`n"), (New-Object System.Text.UTF8Encoding($false)))

Write-Host "[1/3] Installing Stock A boot-key probe and /userdisk/skip_re/skip_login.sh..."
& adb -s $Serial shell "mkdir -p /userdisk/a7os/bin /userdisk/a7os/logs /userdisk/skip_re"
& adb -s $Serial push $BootKeyBin "/userdisk/a7os/bin/a7-boot-key"
& adb -s $Serial push $lfSkip "/userdisk/skip_re/skip_login.sh"
& adb -s $Serial shell "chmod 0755 /userdisk/a7os/bin/a7-boot-key /userdisk/skip_re/skip_login.sh"

$cmdline = (& adb -s $Serial shell "cat /proc/cmdline").Trim()
Write-Host "[2/3] Updating Slot B (/usr/bin/a7-shell & /etc/init.d/S85default-slot-a)..."
if ($cmdline -match "androidboot\.slot_suffix=_a") {
    & adb -s $Serial push $ShellBin "/tmp/.new_a7_shell"
    & adb -s $Serial push $lfS85 "/tmp/.new_S85default_slot_a"
    $cmd = @'
set -e
mkdir -p /tmp/mnt_b
umount /tmp/mnt_b 2>/dev/null || true
mount -t ext4 /dev/mmcblk0p10 /tmp/mnt_b
cp -f /tmp/.new_a7_shell /tmp/mnt_b/usr/bin/a7-shell
cp -f /tmp/.new_S85default_slot_a /tmp/mnt_b/etc/init.d/S85default-slot-a
chmod 0755 /tmp/mnt_b/usr/bin/a7-shell /tmp/mnt_b/etc/init.d/S85default-slot-a
ls -la /tmp/mnt_b/usr/bin/a7-shell /tmp/mnt_b/etc/init.d/S85default-slot-a
md5sum /tmp/mnt_b/usr/bin/a7-shell /userdisk/a7os/bin/a7-boot-key /userdisk/skip_re/skip_login.sh /tmp/mnt_b/etc/init.d/S85default-slot-a
sync
umount /tmp/mnt_b
rmdir /tmp/mnt_b
rm -f /tmp/.new_a7_shell /tmp/.new_S85default_slot_a
'@ -replace "`r`n", "`n"
    & adb -s $Serial shell $cmd
} elseif ($cmdline -match "androidboot\.slot_suffix=_b") {
    & adb -s $Serial push $ShellBin "/usr/bin/a7-shell.new"
    & adb -s $Serial push $lfS85 "/etc/init.d/S85default-slot-a"
    $cmd = @'
set -e
chmod 0755 /usr/bin/a7-shell.new /etc/init.d/S85default-slot-a
mv -f /usr/bin/a7-shell.new /usr/bin/a7-shell
md5sum /usr/bin/a7-shell /userdisk/a7os/bin/a7-boot-key /userdisk/skip_re/skip_login.sh /etc/init.d/S85default-slot-a
sync
'@ -replace "`r`n", "`n"
    & adb -s $Serial shell $cmd
} else {
    throw "Unrecognized active slot in cmdline: $cmdline"
}

Write-Host "[3/3] Verifying live a7-boot-key exit code (expect 1 when Voice key not held)..."
& adb -s $Serial shell '/userdisk/a7os/bin/a7-boot-key --confirm-ms 50; echo "BOOT_KEY_RC=$?"'
Remove-Item -Recurse -Force $tmpDir
Write-Host "DEPLOY COMPLETE."
