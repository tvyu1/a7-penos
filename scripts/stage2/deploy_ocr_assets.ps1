param(
    [string]$Serial = "",
    [string]$StockOutput = ""
)

$ErrorActionPreference = "Stop"

if ([string]::IsNullOrWhiteSpace($Serial)) {
    $devs = @(& adb devices | Select-String -Pattern '^(\S+)\s+device$' | ForEach-Object { $_.Matches[0].Groups[1].Value })
    if ($devs.Count -eq 0) { throw "未检测到已授权的 ADB 设备，请确认 USB 调试已开启并连接电脑。" }
    if ($devs.Count -gt 1) { throw "检测到多台 ADB 设备 ($($devs -join ', '))，请使用 -Serial 指定目标设备序列号。" }
    $Serial = $devs[0]
    Write-Host "自动选择 ADB 设备: $Serial" -ForegroundColor Cyan
}

if ([string]::IsNullOrWhiteSpace($StockOutput)) {
    throw "请通过 -StockOutput 指定本机原厂固件解包后的 output 目录（本仓库不包含闭源模型文件）。"
}

$libs = @(
    "libs\librknnmrt.so",
    "libs\libYoudaoStitch.so"
)
$models = @(
    "ocr\peach-detect-v1.0.1-v10.0.0.0.rknn",
    "ocr\peach-rec-32x1280-v10.0.0.0.rknn",
    "ocr\label.skq.23500",
    "ocr\rv1106.cfg"
)

foreach ($rel in ($libs + $models)) {
    $full = Join-Path $StockOutput $rel
    if (-not (Test-Path $full)) {
        throw "Missing stock OCR asset: $full"
    }
}

Write-Host "[1/3] Creating /userdisk/a7os/lib and /userdisk/a7os/models/ocr on $Serial..."
adb -s $Serial shell "mkdir -p /userdisk/a7os/lib /userdisk/a7os/models/ocr"

Write-Host "[2/3] Pushing NPU runtime and stitcher libraries..."
foreach ($rel in $libs) {
    $src = Join-Path $StockOutput $rel
    $name = Split-Path $src -Leaf
    adb -s $Serial push $src "/userdisk/a7os/lib/$name"
}

Write-Host "[3/3] Pushing RKNN OCR models and label table..."
foreach ($rel in $models) {
    $src = Join-Path $StockOutput $rel
    $name = Split-Path $src -Leaf
    adb -s $Serial push $src "/userdisk/a7os/models/ocr/$name"
}

adb -s $Serial shell "chmod 0755 /userdisk/a7os/lib/*.so && chmod 0644 /userdisk/a7os/models/ocr/* && sync && ls -lh /userdisk/a7os/lib /userdisk/a7os/models/ocr"
Write-Host "OCR NPU assets deployed successfully."
