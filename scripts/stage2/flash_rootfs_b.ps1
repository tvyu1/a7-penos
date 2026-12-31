param(
    [string]$Serial = "",
    [string]$BackupDir = "e:\a7kaifa\a7-backups\4.13.2-pre-stage2",
    [string]$ImagePath = "e:\a7kaifa\a7-penos\build\stage2\rootfs_b.ext4",
    [switch]$RebootToSlotB
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($Serial)) {
    $devs = @(& adb devices | Select-String -Pattern '^(\S+)\s+device$' | ForEach-Object { $_.Matches[0].Groups[1].Value })
    if ($devs.Count -eq 0) { throw "未检测到已授权的 ADB 设备，请确认 USB 调试已开启并连接电脑。" }
    if ($devs.Count -gt 1) { throw "检测到多台 ADB 设备 ($($devs -join ', '))，请使用 -Serial 指定目标设备序列号。" }
    $Serial = $devs[0]
    Write-Host "自动选择 ADB 设备: $Serial" -ForegroundColor Cyan
}

function Invoke-Adb {
    param([string[]]$AdbArgs)
    $out = & adb -s $Serial @AdbArgs 2>&1
    if ($LASTEXITCODE -ne 0) {
        throw "adb $($AdbArgs -join ' ') failed (exit $LASTEXITCODE): $out"
    }
    return ($out -join "`n").Trim()
}

Write-Host "=== [1/6] Pre-flight safety assertions ==="
$shaFile = Join-Path $BackupDir "SHA256SUMS.txt"
if (-not (Test-Path $shaFile)) {
    throw "ABORT: Backup manifest missing at $shaFile. Run scripts/stage2/backup_partitions.ps1 first!"
}
if (-not (Test-Path $ImagePath)) {
    throw "ABORT: Rootfs image missing at $ImagePath. Run scripts/stage2/build_rootfs_b.sh first!"
}

$cmdline = Invoke-Adb @("shell", "cat /proc/cmdline")
if ($cmdline -notmatch "androidboot\.slot_suffix=_a" -or $cmdline -notmatch "root=/dev/mmcblk0p9") {
    throw "ABORT: Device is NOT booted on Stock Slot A (mmcblk0p9 / _a)! cmdline=$cmdline"
}
Write-Host "  Confirmed active slot = _a (root=/dev/mmcblk0p9)"

$mounts = Invoke-Adb @("shell", "cat /proc/mounts")
if ($mounts -match "/dev/mmcblk0p10") {
    throw "ABORT: /dev/mmcblk0p10 (rootfs_b) is currently mounted!"
}
Write-Host "  Confirmed /dev/mmcblk0p10 (rootfs_b) is unmounted and idle"

Write-Host "=== [2/6] Compressing rootfs_b.ext4 in WSL ==="
$gzPath = "$ImagePath.gz"
$wslImg = "/mnt/" + ($ImagePath.Substring(0,1).ToLower()) + ($ImagePath.Substring(2) -replace '\\','/')
$wslGz  = "$wslImg.gz"
& wsl -d wslmanp -u root -- bash -c "gzip -1 -c '$wslImg' > '$wslGz' && ls -lh '$wslGz'"
if ($LASTEXITCODE -ne 0) { throw "gzip compression failed" }

$hostSha = (Get-FileHash -Path $gzPath -Algorithm SHA256).Hash.ToLower()
Write-Host "  Host gzip SHA256: $hostSha"

Write-Host "=== [3/6] Pushing rootfs_b.ext4.gz to /userdisk/a7os/ and verifying SHA256 ==="
Invoke-Adb @("shell", "mkdir -p /userdisk/a7os") | Out-Null
Invoke-Adb @("push", $gzPath, "/userdisk/a7os/rootfs_b.ext4.gz") | Out-Null
$devShaLine = Invoke-Adb @("shell", "sha256sum /userdisk/a7os/rootfs_b.ext4.gz")
$devSha = ($devShaLine -split '\s+')[0].ToLower()
if ($devSha -ne $hostSha) {
    throw "ABORT: SHA256 mismatch! host=$hostSha dev=$devSha"
}
Write-Host "  Device SHA256 matched: $devSha"

Write-Host "=== [4/6] Flashing ONLY idle /dev/mmcblk0p10 (rootfs_b) ==="
$flashOut = Invoke-Adb @("shell", "gzip -dc /userdisk/a7os/rootfs_b.ext4.gz | dd of=/dev/mmcblk0p10 bs=1M conv=fsync 2>&1 && sync")
Write-Host $flashOut

Write-Host "=== [5/6] Running e2fsck + resize2fs to full 1280 MiB + mount verification ==="
$verifyCmd = @'
set -e
e2fsck -fy /dev/mmcblk0p10 || rc=$?
if [ "${rc:-0}" -gt 1 ]; then echo "e2fsck failed rc=$rc"; exit 1; fi
resize2fs /dev/mmcblk0p10
e2fsck -fn /dev/mmcblk0p10
mkdir -p /tmp/verify_b
mount -t ext4 -o ro /dev/mmcblk0p10 /tmp/verify_b
for f in /tmp/verify_b/usr/bin/a7-shell /tmp/verify_b/usr/bin/adbd /tmp/verify_b/usr/sbin/dropbear /tmp/verify_b/usr/bin/get_pcba_version /tmp/verify_b/etc/inittab /tmp/verify_b/etc/init.d/S15usb-adb /tmp/verify_b/etc/init.d/S90a7-shell; do
    [ -e "$f" ] || { echo "MISSING: $f"; umount /tmp/verify_b; exit 1; }
done
df -h /tmp/verify_b
umount /tmp/verify_b
rmdir /tmp/verify_b
rm -f /userdisk/a7os/rootfs_b.ext4.gz
echo "VERIFY_B_OK"
'@ -replace "`r`n", "`n"
$verifyOut = Invoke-Adb @("shell", $verifyCmd)
Write-Host $verifyOut
if ($verifyOut -notmatch "VERIFY_B_OK") {
    throw "Verification of /dev/mmcblk0p10 failed!"
}

Write-Host "=== [6/6] Current A/B slot metadata ==="
Write-Host (Invoke-Adb @("shell", "update_engine --misc=display"))

if ($RebootToSlotB) {
    Write-Host "=== Switching to Slot B (trial boot: tries_remaining=3, successful_boot=0) and rebooting ==="
    Write-Host (Invoke-Adb @("shell", "update_engine --misc=other && update_engine --misc=display && sync"))
    & adb -s $Serial shell "reboot" 2>$null
    Write-Host "Reboot command sent. Wait ~15s for B-slot A7-PenOS boot."
} else {
    Write-Host ""
    Write-Host "Flashed and verified /dev/mmcblk0p10 cleanly (NOT rebooted yet)."
    Write-Host "To trial-boot Slot B, run with -RebootToSlotB."
}
