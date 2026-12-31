param(
    [string]$Serial = "",
    [switch]$Start
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($Serial)) {
    $devs = @(& adb devices | Select-String -Pattern '^(\S+)\s+device$' | ForEach-Object { $_.Matches[0].Groups[1].Value })
    if ($devs.Count -eq 0) { throw "未检测到已授权的 ADB 设备，请确认 USB 调试已开启并连接电脑。" }
    if ($devs.Count -gt 1) { throw "检测到多台 ADB 设备 ($($devs -join ', '))，请使用 -Serial 指定目标设备序列号。" }
    $Serial = $devs[0]
    Write-Host "自动选择 ADB 设备: $Serial" -ForegroundColor Cyan
}

$RepoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$BinPath = Join-Path $RepoRoot "build\arm\a7-shell"
$CtlPath = Join-Path $RepoRoot "scripts\stage1\a7os-ctl"

# Convert Windows path (e.g. E:\a7kaifa\a7-penos) to WSL path (/mnt/e/a7kaifa/a7-penos)
if ($RepoRoot -match '^([A-Za-z]):\\(.*)$') {
    $Drive = $Matches[1].ToLower()
    $Rest = $Matches[2] -replace '\\', '/'
    $WslRepoRoot = "/mnt/$Drive/$Rest"
} else {
    $WslRepoRoot = "/mnt/e/a7kaifa/a7-penos"
}

Write-Host "[1/5] Building stripped ARMv7 a7-shell in WSL ($WslRepoRoot)..." -ForegroundColor Cyan
wsl -d wslmanp -u root -- make -C $WslRepoRoot strip
if ($LASTEXITCODE -ne 0) {
    throw "WSL build failed with exit code $LASTEXITCODE"
}

if (-not (Test-Path $BinPath)) {
    throw "Missing built binary: $BinPath"
}
if (-not (Test-Path $CtlPath)) {
    throw "Missing control script: $CtlPath"
}

Write-Host "[2/5] Verifying Unix LF line endings on a7os-ctl..." -ForegroundColor Cyan
$ctlBytes = [System.IO.File]::ReadAllBytes($CtlPath)
if ($ctlBytes -contains 0x0D) {
    Write-Host "  Normalizing CRLF -> LF on $CtlPath" -ForegroundColor Yellow
    $lfBytes = New-Object System.Collections.Generic.List[byte]
    foreach ($b in $ctlBytes) {
        if ($b -ne 0x0D) { [void]$lfBytes.Add($b) }
    }
    [System.IO.File]::WriteAllBytes($CtlPath, $lfBytes.ToArray())
}

Write-Host "[3/5] Checking ADB device $Serial and creating /userdisk/a7os directories..." -ForegroundColor Cyan
$state = (& adb -s $Serial get-state).Trim()
if ($LASTEXITCODE -ne 0 -or $state -ne "device") {
    throw "ADB device $Serial is not ready (state='$state')"
}

& adb -s $Serial shell "mkdir -p /userdisk/a7os/bin /userdisk/a7os/etc/dropbear /userdisk/a7os/apps /userdisk/a7os/logs"
if ($LASTEXITCODE -ne 0) {
    throw "Failed to create /userdisk/a7os directories on device"
}

Write-Host "[4/5] Pushing a7-shell and a7os-ctl to /userdisk/a7os/bin/..." -ForegroundColor Cyan
# Push to .new then atomically move to avoid ETXTBSY if a7-shell is currently running
& adb -s $Serial push $BinPath /userdisk/a7os/bin/a7-shell.new
if ($LASTEXITCODE -ne 0) { throw "Failed to push a7-shell" }

& adb -s $Serial push $CtlPath /userdisk/a7os/bin/a7os-ctl.new
if ($LASTEXITCODE -ne 0) { throw "Failed to push a7os-ctl" }

& adb -s $Serial shell "mv -f /userdisk/a7os/bin/a7-shell.new /userdisk/a7os/bin/a7-shell && mv -f /userdisk/a7os/bin/a7os-ctl.new /userdisk/a7os/bin/a7os-ctl && chmod 0755 /userdisk/a7os/bin/a7-shell /userdisk/a7os/bin/a7os-ctl && sync"
if ($LASTEXITCODE -ne 0) { throw "Failed to finalize binaries on device" }

Write-Host "[5/5] Verifying MD5 checksums between Windows host and device..." -ForegroundColor Cyan
$hostBinMd5 = (Get-FileHash -Algorithm MD5 -Path $BinPath).Hash.ToLower()
$hostCtlMd5 = (Get-FileHash -Algorithm MD5 -Path $CtlPath).Hash.ToLower()

$devMd5Out = & adb -s $Serial shell "md5sum /userdisk/a7os/bin/a7-shell /userdisk/a7os/bin/a7os-ctl"
if ($LASTEXITCODE -ne 0) { throw "Failed to compute MD5 on device" }

$devBinMd5 = ""
$devCtlMd5 = ""
foreach ($line in ($devMd5Out -split "`r?`n")) {
    $trimmed = $line.Trim()
    if ($trimmed -match '^([0-9a-fA-F]{32})\s+/userdisk/a7os/bin/a7-shell$') {
        $devBinMd5 = $Matches[1].ToLower()
    } elseif ($trimmed -match '^([0-9a-fA-F]{32})\s+/userdisk/a7os/bin/a7os-ctl$') {
        $devCtlMd5 = $Matches[1].ToLower()
    }
}

Write-Host "  a7-shell : host=$hostBinMd5  device=$devBinMd5"
Write-Host "  a7os-ctl : host=$hostCtlMd5  device=$devCtlMd5"

if ($hostBinMd5 -ne $devBinMd5) {
    throw "MD5 mismatch for a7-shell! host=$hostBinMd5 device=$devBinMd5"
}
if ($hostCtlMd5 -ne $devCtlMd5) {
    throw "MD5 mismatch for a7os-ctl! host=$hostCtlMd5 device=$devCtlMd5"
}

Write-Host "MD5 verification PASSED." -ForegroundColor Green

if ($Start) {
    Write-Host "Starting Stage 1 via /userdisk/a7os/bin/a7os-ctl start..." -ForegroundColor Cyan
    & adb -s $Serial shell "/userdisk/a7os/bin/a7os-ctl start"
    if ($LASTEXITCODE -ne 0) {
        throw "a7os-ctl start failed with exit code $LASTEXITCODE"
    }
}
