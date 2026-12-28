# A7-PenOS 扫描学习与搜题扩展 SDK 规范（v2）

本文档定义了 A7-PenOS（有道词典笔 A7 / RV1106G）的**多行扫描、数学公式格式、长条与配图智能拼接、以及学习/搜题数据包（Study Bundle）**接口规范，同时汇总了原生合入的**有道云端语音转文字（`youdao_ws`）**接入说明，供后续开发「拍搜/扫题 App」「AI 讲题助手」「错题本」「扫描数学输入法」直接对接。

---

## 1. 功能架构与数据流

```text
SC2356 100fps Y8 帧流
   │
   ▼
[a7_scan_session_t] ──► 单条滑动 ──► 离线 NPU (libYoudaoStitch) ──► OCR 原文 + 高精度长条灰度图
   │                         │              (或非 NPU 纯 C 拼接器)
   │                         ▼
   │               数学开关 & 格式引擎 (scan_math.c)
   │               ├─ plain    : Unicode 数学符号规整（≤ ≥ ≠ ± × ÷）
   │               ├─ latex    : 混排智能切分，公式段转 $...$（\frac, \sqrt, 希腊字母, 几何符号）
   │               └─ markdown : 正文 + 行内/块级 $$...$$ + 拼图链接
   │
   ├─► 多行模式 = 关 : 抬笔立即 finalize → 产出单条文本 + 长条 PNG + Study Bundle JSON
   └─► 多行模式 = 开 : 进入 10s 续扫倒计时（可配置 2~30s），窗口内可继续压笔追加多行/配图
                         │
                         ▼ (超时 / 手动完成 / 达到最大16条)
              [a7_scan_compose_canvas] 智能排版画布合成
               ┌──────────────────────────────────────────────┐
               │ pad                                          │
               │ [ 第1行：连续题目正文（左对齐）          ]    │  <─ text_bbox
               │ [ 第2行：连续题目公式 x² + 2x - 3 = 0    ]    │     右边界 align_right
               │ [ 第3行：连续题目提问                    ]    │
               │                ── section_gap ──             │
               │                        [ 不连续配图 1 ]      │  <─ figure_bbox
               │                        [ 不连续配图 2 ]      │     x = align_right - fig_w
               └──────────────────────────────────────────────┘     (与连续内容右侧严格对齐!)
                         │
                         ▼
         /userdisk/a7os/scans/<session_id>.png   (8-bit 灰度无损 PNG)
         /userdisk/a7os/scans/<session_id>.json  (Schema v1 搜题学习数据包)
```

---

## 2. 持久化配置与可开关参数

配置文件：`/userdata/a7os/ocr.conf`（可通过 `a7_ocr_config_load/save` 或 `a7-ocr --set-config` 读写）：

| 配置键 | 默认值 | 取值范围 / 说明 |
| --- | --- | --- |
| `provider` | `npu_local` | `npu_local`（离线 RV1106 NPU）\| `http_api`（云端视觉/公式 OCR）\| `hook` |
| `multi_line` | `0` | `0`=单行速扫，`1`=多行续扫（可实时开关） |
| `ten_line` | `0` | `0`=标准居中单行识别，`1`=**一目十行模式**（识别视野内上下全部完整小字行 + 跨扫自动去重 + 保留缩进/空行排版） |
| `multi_line_window_ms` | `10000` | 多行续扫时间窗（ms，范围 `2000..30000`，默认 10 秒） |
| `figure_gap_ms` | `3500` | 自动判别不连续配图的停顿辅助阈值（ms） |
| `math_mode` | `0` | `0`=关闭数学规整，`1`=启用数学纠错与公式格式转换 |
| `format` | `plain` | `plain` \| `latex` \| `markdown` |
| `save_stitched_img` | `1` | `1`=每次 finalize 自动落盘 `.png` 与 `.json` 学习数据包 |
| `save_dir` | `/userdisk/a7os/scans` | 拼接图片与搜题数据包输出目录 |

---

## 3. 连续内容 vs 不连续配图分类与右对齐拼接规则

### 3.1 分类判定（显式优先 + 自动启发）

每条扫描 `stroke` 归类为 `a7_strip_kind_t`：

1. **显式标记（最高优先级）**：调用 `a7_scan_session_set_next_kind(sess, A7_STRIP_KIND_FIGURE)`（或在 UI 点按「标配图」按钮），下一条扫描无论是否含标号字母（如几何图中的 `A, B, C, O`），一律归入不连续配图区；扫完该条自动重置回 `A7_STRIP_KIND_AUTO`。
2. **自动判定（`A7_STRIP_KIND_AUTO`）**：结合每条长条图的 OCR 文本、墨水比例 `ink_ratio`、边缘梯度密度 `edge_ratio` 与停顿间隔 `gap_from_prev_ms`：
   - **纯图形/几何配图**：OCR 文字为空（0 字符），但 `ink_ratio >= 0.012` 或 `edge_ratio >= 0.015` → 自动判定为 `A7_STRIP_KIND_FIGURE`。
   - **少量标号配图**：已有前序正文，OCR 仅 `<= 2` 个非数学噪点字符，且 `ink_ratio >= 0.025` 或 `edge_ratio >= 0.030` → 自动判定为 `A7_STRIP_KIND_FIGURE`。
   - **长停顿附扫配图**：已有前序正文，停顿 `>= figure_gap_ms`（默认 3.5s），OCR 稀疏（`<= 4` 非数学字符）且图像边缘显著（`ink_ratio >= 0.035` 或 `edge_ratio >= 0.045`）→ 自动判定为 `A7_STRIP_KIND_FIGURE`。
   - **连续正文/数学行**：识别到正常文字或数学表达式 → 归入 `A7_STRIP_KIND_TEXT` 或 `A7_STRIP_KIND_MATH`。

### 3.2 几何排版约束

调用 `a7_scan_compose_canvas()` 时严格遵守以下几何不变量（已纳入 `test_core` 单元测试断言）：

- 画布底色：基于全部子图 85 百分位亮度自动估计纸张背景灰度 `bg_luma ∈ [215, 252]`，消除拼接黑边。
- 连续题目内容块（`TEXT` / `MATH`）：
  - 按扫描顺序从 `(x = pad, y = pad)` 自上而下垂直拼接，行距 `line_gap`（默认 `10px`），左对齐。
  - 内容块右边界：`content_right = pad + max(w_text_i)`。
- 不连续配图块（`FIGURE`）：
  - 位于连续题目内容块**下方**：起始纵坐标 `fig_y0 = text_bbox.y + text_bbox.h + section_gap`（默认 `section_gap = 18px`）。
  - 水平方向**与连续题目内容右侧严格对齐**：
    - `align_right = pad + max(text_max_w, fig_max_w)`（当题干宽于或等于配图时，精确等于 `text_bbox.x + text_bbox.w`）
    - 每张配图 `j` 放置坐标：`x = align_right - fig_j.w`，多张配图向下依次排列（间距 `fig_gap = 10px`）并共同右侧对齐。
- 单张最大画布保护：`2400 × 2400` 灰度（防止单核 90 MiB 内存溢出）。

---

## 4. C SDK 核心 API 速查（`include/a7os/scan_session.h`）

### 4.1 典型学习/搜题 App 集成示例

```c
#include "a7os/ocr.h"
#include "a7os/scan_session.h"

a7_ocr_config_t ocfg;
a7_ocr_config_load(A7OS_OCR_CONF_PATH, &ocfg);
a7_ocr_t *ocr = a7_ocr_init(&ocfg);

a7_scan_options_t opt;
a7_scan_options_from_ocr_cfg(&ocfg, &opt);
opt.multi_line = true;           /* 开启多行 10s 续扫 */
opt.window_ms  = 10000;          /* 10s 窗口 */
opt.math_mode  = true;           /* 开启数学识别格式 */
opt.format     = A7_OCR_FORMAT_LATEX;
opt.save_images = true;

a7_scan_session_t *sess = a7_scan_session_create(ocr, &opt);

/* 1) 每次压笔 -> 100fps 喂帧 -> 抬笔结束一条 */
a7_scan_session_begin_stroke(sess, frame_w, frame_h);
/* ... 100fps loop: a7_scan_session_push_y8(sess, y8, stride); ... */
a7_scan_stroke_t sum;
a7_scan_session_end_stroke(sess, now_ms, &sum);

/* 可选：用户点击「标配图」准备扫几何图 */
a7_scan_session_set_next_kind(sess, A7_STRIP_KIND_FIGURE);

/* 2) 主循环 tick 检测 10s 到期（或用户主动点完成） */
if (a7_scan_session_should_finalize(sess, now_ms)) {
    a7_study_payload_t payload;
    if (a7_scan_session_finalize(sess, &payload)) {
        /* 直接把 payload.formatted_text + payload.image_png_path
         * 以及 payload.text_bbox / payload.figure_bbox 送给搜题/VLM 后端！ */
        printf("Study bundle: %s\nPNG: %s\nLaTeX: %s\n",
               payload.bundle_json_path,
               payload.image_png_path,
               payload.latex_text);
        a7_study_payload_free(&payload);
    }
}
```

### 4.2 关键辅助函数

- **一目十行多行切分、去重与保格式**：`a7_scan_segment_text_rows()`、`a7_scan_line_similarity()`、`a7_scan_tenline_merge_lines()`、`a7_scan_tenline_render_doc()`、`a7_ocr_recognize_tenline_y8()`
- **动态热切换开关**：`a7_scan_session_set_options(sess, &opt)`、`a7_ocr_set_ten_line(ocr, enable)`
- **误扫撤销上一条**：`a7_scan_session_undo_last(sess)`
- **剩余续扫倒计时**：`a7_scan_session_remaining_ms(sess, now_ms)`
- **数学独立工具**：`a7_scan_text_has_math()`, `a7_scan_math_normalize()`, `a7_scan_math_to_latex()`, `a7_scan_format_line()`
- **独立画布与 PNG 导出**：`a7_scan_compose_canvas()`, `a7_scan_save_png_y8()`, `a7_scan_save_pgm_y8()`, `a7_scan_gray_to_rgb565_fit()`

---

## 5. 搜题数据包（Study Bundle JSON）Schema v1

每次会话完成且 `save_images=true` 时，自动在 `/userdisk/a7os/scans/` 生成配对文件：
- `<session_id>.png`：无损 8-bit 灰度拼图（可直接用 LVGL / 文件管理器预览，或 multipart 上传搜题/多模态 VLM API）
- `<session_id>.json`：结构化元数据包，格式如下：

```json
{
  "schema_version": 1,
  "session_id": "scan_20261229_011502_001",
  "created_ms": 1798478102000,
  "multi_line": true,
  "math_mode": true,
  "has_math": true,
  "format": "latex",
  "stroke_count": 3,
  "text_line_count": 2,
  "figure_count": 1,
  "total_frames": 248,
  "elapsed_ms": 420,
  "plain_text": "已知△ABC中∠C=90°\n若x²+2x-3=0，求1/2x的值",
  "latex_text": "已知$\\triangle ABC$中$\\angle C=90^{\\circ}$\n若$x^{2}+2x-3=0$，求$\\frac{1}{2}x$的值",
  "formatted_text": "已知$\\triangle ABC$中$\\angle C=90^{\\circ}$\n若$x^{2}+2x-3=0$，求$\\frac{1}{2}x$的值",
  "image": {
    "png_path": "/userdisk/a7os/scans/scan_20261229_011502_001.png",
    "width": 524,
    "height": 236,
    "text_bbox": {"x": 12, "y": 12, "w": 500, "h": 110},
    "figure_bbox": {"x": 312, "y": 140, "w": 200, "h": 84}
  },
  "strokes": [
    {
      "index": 0,
      "kind": "math",
      "frames": 96,
      "gap_ms": 0,
      "bbox": {"x": 12, "y": 12, "w": 500, "h": 50},
      "raw_text": "已知△ABC中∠C=90°",
      "fmt_text": "已知$\\triangle ABC$中$\\angle C=90^{\\circ}$",
      "strip_png": ""
    },
    {
      "index": 2,
      "kind": "figure",
      "frames": 74,
      "gap_ms": 4100,
      "bbox": {"x": 312, "y": 140, "w": 200, "h": 84},
      "raw_text": "",
      "fmt_text": "",
      "strip_png": ""
    }
  ]
}
```

### 后续搜题 / AI 讲题 App 推荐对接路径

1. **纯文本/公式快搜**：直接读取 `plain_text` 或 `latex_text` 检索本地/在线题库。
2. **多模态拍搜 / 图文几何搜题（推荐）**：当 `figure_count > 0` 或 `has_math == true` 时，直接将 `image.png_path`（含题干 + 右对齐下部配图）与 `latex_text` 一并提交给多模态搜题 API / 视觉大模型（VLM），并可附带 `text_bbox` / `figure_bbox` 提示模型关注几何附图区域。
3. **无代码脚本 / 命令行集成**：调用 `a7-ocr --stream --multiline --math --format latex --bundle-dir /userdisk/a7os/scans`，stdout 直接输出单行 JSON（含 `bundle_json` 与 `image_png` 路径）。

---

## 6. 命令行速查（`a7-ocr` & `a7-asr`）

```bash
# 查看当前 OCR/多行/数学配置与 NPU 状态
a7-ocr --status

# 持久化开启多行 10s 续扫 + 数学 LaTeX 格式
a7-ocr --set-config --multiline --window-ms 10000 --math --format latex

# 交互式多行扫描（10s 窗口内连续压笔，按语音键提前结束）并导出拼图与搜题包
a7-ocr --stream 10000 --multiline --math --format latex --save-img /tmp/question.png

# 语音转文字（默认使用合入的 A 槽原生有道云端 WebSocket ASR，无需 API Key）
a7-asr --status
a7-asr --wav /tmp/sample.wav
a7-asr --record 3000 /tmp/rec.wav
```

---

## 7. 原生有道云端语音转文字（`youdao_ws`）合入说明

B 槽 `liba7hal.a` 已原生内置 A 槽原系统主力语音识别协议（`YSpeechShortAsr`，`wss://hardware-wrapper-server.youdao.com/ws/asr`）：
- **零 A 槽 `.so` 依赖**：仅动态加载 B 槽已有 `/usr/lib/libssl.so.1.1` + `libcrypto.so.1.1` 及 CA 证书，峰值 RSS 仅 ~3.9 MiB。
- **开箱即用**：`/userdata/a7os/asr.conf` 默认 `provider=youdao_ws`，连接 Wi-Fi 后免填 API Key 即可进行中英文混合语音转文字（自动附加轻量化软件 AGC 增益限幅，兼容 `openai_compat` / `hook` / `local_only` 降级）。
- 学习类 App 可结合「多行扫题 + 语音追问（`a7_asr_recognize_wav`）」直接构建「扫题 + 语音答疑」完整闭环。
