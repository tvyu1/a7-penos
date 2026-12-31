param(
    [string]$Serial = "",
    [string]$OutDir = "e:\a7kaifa\a7-backups\4.13.2-pre-stage2"
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($Serial)) {
    $devs = @(& adb devices | Select-String -Pattern '^(\S+)\s+device$' | ForEach-Object { $_.Matches[0].Groups[1].Value })
    if ($devs.Count -eq 0) { throw "未检测到已授权的 ADB 设备，请确认 USB 调试已开启并连接电脑。" }
    if ($devs.Count -gt 1) { throw "检测到多台 ADB 设备 ($($devs -join ', '))，请使用 -Serial 指定目标设备序列号。" }
    $Serial = $devs[0]
    Write-Host "自动选择 ADB 设备: $Serial" -ForegroundColor Cyan
}

$Partitions = @("env", "idblock", "uboot", "misc", "meta", "boot_a", "boot_b")
$RemoteStageDir = "/userdisk/a7os"

Write-Host "[1/5] Checking ADB connectivity for $Serial..." -ForegroundColor Cyan
$state = (& adb -s $Serial get-state).Trim()
if ($LASTEXITCODE -ne 0 -or $state -ne "device") {
    throw "ADB device $Serial is not ready (state='$state')"
}

Write-Host "[2/5] Asserting live device is booted on stock slot _a (/dev/mmcblk0p9)..." -ForegroundColor Cyan
$cmdline = (& adb -s $Serial shell "cat /proc/cmdline" | Out-String).Trim()
if ($LASTEXITCODE -ne 0 -or [string]::IsNullOrWhiteSpace($cmdline)) {
    throw "Failed to read /proc/cmdline from device"
}
if ($cmdline -notmatch '(^|\s)androidboot\.slot_suffix=_a(\s|$)') {
    throw "ABORT: Device is NOT on slot _a! /proc/cmdline: $cmdline"
}
if ($cmdline -notmatch '(^|\s)root=/dev/mmcblk0p9(\s|$)') {
    throw "ABORT: Device root is NOT /dev/mmcblk0p9! /proc/cmdline: $cmdline"
}
Write-Host "  Verified: androidboot.slot_suffix=_a and root=/dev/mmcblk0p9" -ForegroundColor Green

Write-Host "[3/5] Preparing output directory $OutDir and remote staging dir $RemoteStageDir..." -ForegroundColor Cyan
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
& adb -s $Serial shell "mkdir -p $RemoteStageDir"
if ($LASTEXITCODE -ne 0) {
    throw "Failed to ensure $RemoteStageDir exists on device"
}

$Results = @()
$HashByPart = @{}

Write-Host "[4/5] Performing read-only backup & SHA256 verification of $($Partitions.Count) critical partitions..." -ForegroundColor Cyan
foreach ($part in $Partitions) {
    $devPath = "/dev/block/by-name/$part"
    $remoteTmp = "$RemoteStageDir/.bak_$part.img"
    $localFile = Join-Path $OutDir "$part.img"

    Write-Host "  -> Backing up $part ($devPath)..." -ForegroundColor Yellow

    # Compute device-side SHA256 and exact partition byte size directly on block device
    $devInfoOut = (& adb -s $Serial shell "sha256sum $devPath && wc -c < $devPath" | Out-String)
    if ($LASTEXITCODE -ne 0) {
        throw "Failed to hash/measure $devPath on device"
    }

    $devLines = @($devInfoOut -split "`r?`n" | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne "" })
    if ($devLines.Count -lt 2) {
        throw "Unexpected sha256sum/size output for $part`: $devInfoOut"
    }

    if ($devLines[0] -notmatch '^([0-9a-fA-F]{64})\s+') {
        throw "Failed to parse device SHA256 for $part from: $($devLines[0])"
    }
    $devSha = $Matches[1].ToLower()

    if ($devLines[1] -notmatch '^(\d+)$') {
        throw "Failed to parse device byte size for $part from: $($devLines[1])"
    }
    [int64]$devBytes = [int64]$Matches[1]

    try {
        # Binary-safe transfer: dd to temporary file on /userdisk, adb pull, then remove temp file
        & adb -s $Serial shell "dd if=$devPath of=$remoteTmp bs=1M 2>/dev/null && sync"
        if ($LASTEXITCODE -ne 0) {
            throw "dd failed for $part"
        }

        if (Test-Path $localFile) {
            Remove-Item -Force $localFile
        }
        & adb -s $Serial pull $remoteTmp $localFile | Out-Null
        if ($LASTEXITCODE -ne 0 -or -not (Test-Path $localFile)) {
            throw "adb pull failed for $part"
        }
    }
    finally {
        & adb -s $Serial shell "rm -f $remoteTmp" | Out-Null
    }

    [int64]$localBytes = (Get-Item $localFile).Length
    if ($localBytes -ne $devBytes) {
        throw "Byte size mismatch for $part! device=$devBytes local=$localBytes"
    }

    $localSha = (Get-FileHash -Algorithm SHA256 -Path $localFile).Hash.ToLower()
    if ($localSha -ne $devSha) {
        throw "SHA256 mismatch for $part! device=$devSha local=$localSha"
    }

    $HashByPart[$part] = $localSha
    $Results += [PSCustomObject]@{
        Partition = $part
        Bytes     = $localBytes
        SHA256    = $localSha
    }

    Write-Host ("     OK: {0} bytes | SHA256={1}" -f $localBytes, $localSha) -ForegroundColor Green
}

Write-Host "[5/5] Verifying boot_a == boot_b and writing SHA256SUMS.txt..." -ForegroundColor Cyan
if ($HashByPart["boot_a"] -ne $HashByPart["boot_b"]) {
    throw "ABORT: boot_a SHA256 ($($HashByPart['boot_a'])) != boot_b SHA256 ($($HashByPart['boot_b']))!"
}
Write-Host "  Verified: boot_a SHA256 == boot_b SHA256 ($($HashByPart['boot_a']))" -ForegroundColor Green

$sumLines = $Results | ForEach-Object { "$($_.SHA256)  $($_.Partition).img" }
$sumFile = Join-Path $OutDir "SHA256SUMS.txt"
[System.IO.File]::WriteAllText($sumFile, ($sumLines -join "`n") + "`n", (New-Object System.Text.UTF8Encoding($false)))

Write-Host "`nBackup complete! Verified summary written to $sumFile" -ForegroundColor Green
$Results | Format-Table -AutoSize
