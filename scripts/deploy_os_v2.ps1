<#
.SYNOPSIS
    A7-PenOS v2.2 Safe Incremental ADB Deployer (Slot B Only)

.DESCRIPTION
    Deploys freshly compiled ARMv7 binaries, OS services, and all 9 first-party
    native LVGL apps to a connected Youdao Dictionary Pen A7 running Slot B.
    - Strictly refuses to write if the pen is booted on Stock Slot A.
    - Safely pauses a7-watchdog.sh via /tmp/a7os.pause before replacing binaries.
    - Runs /usr/bin/a7-doctor after restart to verify OS health.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File e:\a7kaifa\a7-penos\scripts\deploy_os_v2.ps1
#>
param(
    [string]$Serial = "",
    [switch]$Rebuild
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$ArmDir   = Join-Path $RepoRoot "build\arm"

if ([string]::IsNullOrWhiteSpace($Serial)) {
    $devs = @(& adb devices | Select-String -Pattern '^(\S+)\s+device$' | ForEach-Object { $_.Matches[0].Groups[1].Value })
    if ($devs.Count -eq 0) { throw "未检测到已授权的 ADB 设备，请确认 USB 调试已开启并连接电脑。" }
    if ($devs.Count -gt 1) { throw "检测到多台 ADB 设备 ($($devs -join ', '))，请使用 -Serial 指定目标设备序列号。" }
    $Serial = $devs[0]
    Write-Host "自动选择 ADB 设备: $Serial" -ForegroundColor Cyan
}

function Invoke-Adb {
    param([string[]]$AdbArgs)
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $out = & adb -s $Serial @AdbArgs 2>&1
        $rc = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $prev
    }
    if ($rc -ne 0) {
        throw "adb $($AdbArgs -join ' ') failed (exit=$rc): $out"
    }
    return ($out | Where-Object { $_ -notmatch '^\* daemon ' })
}

if ($Rebuild) {
    Write-Host "[1/5] Rebuilding ARMv7 binaries via WSL (multi-core)..." -ForegroundColor Cyan
    wsl -- bash -c "cd /mnt/e/a7kaifa/a7-penos && make -j`$(nproc) strip"
    if ($LASTEXITCODE -ne 0) { throw "WSL build failed" }
}

Write-Host "[2/5] Verifying ADB connection and Slot B safety guard..." -ForegroundColor Cyan
$state = (Invoke-Adb @("get-state") | Out-String).Trim()
if ($state -ne "device") {
    throw "Device $Serial is not ready (state='$state')."
}
$cmdline = (Invoke-Adb @("shell", "cat /proc/cmdline") | Out-String).Trim()
if ($cmdline -notmatch "slot_suffix=_b" -and $cmdline -notmatch "mmcblk0p10") {
    throw "SAFETY ABORT: Device is NOT booted on Slot B! cmdline=$cmdline"
}
Write-Host "  Confirmed Slot B active." -ForegroundColor Green

Write-Host "[3/5] Pausing watchdog and stopping a7-shell cleanly..." -ForegroundColor Cyan
Invoke-Adb @("shell", "touch /tmp/a7os.pause && killall a7-shell 2>/dev/null || true; sleep 1") | Out-Null

try {
    Write-Host "[4/5] Deploying OS binaries, services, and 9 first-party apps..." -ForegroundColor Cyan
    $binList = @("a7-shell", "a7-ctl", "a7-doctor", "a7-ocr", "a7-asr", "a7-ai")
    foreach ($b in $binList) {
        $local = Join-Path $ArmDir $b
        if (-not (Test-Path $local)) { throw "Missing binary: $local (run with -Rebuild)" }
        Invoke-Adb @("push", $local, "/usr/bin/$b") | Out-Null
        Invoke-Adb @("shell", "chmod 0755 /usr/bin/$b") | Out-Null
        Write-Host "  + /usr/bin/$b"
    }

    # Shell scripts (strip CRLF on device)
    $scripts = @(
        @{ Local = "rootfs-overlay\usr\bin\a7-timesync.sh"; Remote = "/usr/bin/a7-timesync.sh" },
        @{ Local = "rootfs-overlay\usr\bin\a7-pkg";         Remote = "/usr/bin/a7-pkg" },
        @{ Local = "rootfs-overlay\usr\bin\a7-backup";      Remote = "/usr/bin/a7-backup" },
        @{ Local = "rootfs-overlay\usr\bin\a7-watchdog.sh"; Remote = "/usr/bin/a7-watchdog.sh" },
        @{ Local = "rootfs-overlay\etc\init.d\S25timesync"; Remote = "/etc/init.d/S25timesync" },
        @{ Local = "rootfs-overlay\etc\init.d\S90a7-shell"; Remote = "/etc/init.d/S90a7-shell" },
        @{ Local = "rootfs-overlay\etc\init.d\S95watchdog"; Remote = "/etc/init.d/S95watchdog" }
    )
    foreach ($s in $scripts) {
        $local = Join-Path $RepoRoot $s.Local
        Invoke-Adb @("push", $local, "$($s.Remote).tmp") | Out-Null
        Invoke-Adb @("shell", "tr -d '\r' < $($s.Remote).tmp > $($s.Remote) && rm -f $($s.Remote).tmp && chmod 0755 $($s.Remote)") | Out-Null
        Write-Host "  + $($s.Remote)"
    }

    # Lean OS: keep only core demo-scan-voice in /usr/share/a7os/apps/ and prune unwanted bloat apps
    $pruneApps = @("a7-study", "a7-vocab", "a7-notes", "a7-calc", "a7-clock", "a7-reader", "a7-recorder", "a7-term")
    foreach ($pid in $pruneApps) {
        Invoke-Adb @("shell", "rm -rf /usr/share/a7os/apps/$pid") | Out-Null
    }
    $apps = @(
        @{ Id = "demo-scan-voice"; Dir = "demo_scan_voice" }
    )
    foreach ($a in $apps) {
        $binLocal  = Join-Path $ArmDir $a.Id
        $jsonLocal = Join-Path $RepoRoot "apps\$($a.Dir)\app.json"
        $remoteDir = "/usr/share/a7os/apps/$($a.Id)"
        if (-not (Test-Path $binLocal)) { throw "Missing app binary: $binLocal" }
        Invoke-Adb @("shell", "mkdir -p $remoteDir") | Out-Null
        Invoke-Adb @("push", $binLocal, "$remoteDir/$($a.Id)") | Out-Null
        Invoke-Adb @("push", $jsonLocal, "$remoteDir/app.json.tmp") | Out-Null
        Invoke-Adb @("shell", "tr -d '\r' < $remoteDir/app.json.tmp > $remoteDir/app.json && rm -f $remoteDir/app.json.tmp && chmod 0755 $remoteDir/$($a.Id) && chmod 0644 $remoteDir/app.json") | Out-Null
        Write-Host "  + $remoteDir"
    }

    Invoke-Adb @("shell", "sync") | Out-Null
}
finally {
    Write-Host "[5/5] Resuming watchdog & restarting a7-shell..." -ForegroundColor Cyan
    Invoke-Adb @("shell", "rm -f /tmp/a7os.pause; /etc/init.d/S25timesync start 2>/dev/null || true; sleep 2") | Out-Null
}

Write-Host "`nRunning live /usr/bin/a7-doctor health check:" -ForegroundColor Cyan
& adb -s $Serial shell "/usr/bin/a7-doctor"
Write-Host "`nA7-PenOS v2.2 deploy completed!" -ForegroundColor Green
