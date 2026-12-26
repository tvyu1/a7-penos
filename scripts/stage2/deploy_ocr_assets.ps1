param(
    [string]$Serial = "A7PENOS000000001",
    [string]$StockOutput = "E:\a7kaifa\A7jiebao\09_rootfs_a\fs\oem\YoudaoDictPen\output"
)

$ErrorActionPreference = "Stop"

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
