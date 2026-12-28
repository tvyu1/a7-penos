# A7-PenOS 标准 OpenAI 兼容 AI SDK 接入规范（v1）

本文档说明 A7-PenOS（有道词典笔 A7 / RV1106G）内置的标准 OpenAI API 格式调用层（`liba7hal` + `/usr/bin/a7-ai`），为后续开发**AI 搜题讲题、AI 翻译润色、语音多轮对话、视觉多模态问答**等应用提供统一、低内存、开箱即用的底座。

---

## 1. 支持的标准接口与主流服务商

所有端点均按标准 OpenAI REST/SSE 协议实现，兼容绝大多数云端及局域网模型服务：

| 端点 | C SDK 函数 | CLI 命令 | 核心能力 |
| --- | --- | --- | --- |
| `POST /v1/chat/completions` | `a7_ai_chat_complete()` / `a7_ai_ask()` / `a7_ai_chat_send()` | `a7-ai --ask` | 同步 & **SSE 实时流式**、多轮对话、**多模态图文 Vision**、**思考链 `reasoning_content`**（DeepSeek-R1/QwQ）、结构化 JSON 输出（`json_object` / `json_schema`）、Token 用量与首字延迟统计、回调返回 `false` 即刻中止请求 |
| `GET /v1/models` | `a7_ai_list_models()` | `a7-ai --ping` / `--models` | 连通性与密钥校验、拉取可用模型列表 |
| `POST /v1/audio/speech` | `a7_ai_tts_to_file()` | `a7-ai --tts` | 文字转语音（WAV/MP3），可直接交给 `a7_audio_play_wav()` 播报 |
| 扫题 Study Bundle 直连 | `a7_ai_ask_study_bundle()` | `a7-ai --study` | 直接读取 `/userdisk/a7os/scans/scan_xxx.json` + 自动缩放压缩拼图 PNG 发送给 VLM/LLM 讲题 |

### 常见服务商 `base_url` 配置参考

| 服务商 | `base_url` | 典型文本模型 (`model`) | 典型视觉模型 (`vision_model`) |
| --- | --- | --- | --- |
| OpenAI 官方 | `https://api.openai.com/v1` | `gpt-4o-mini` | `gpt-4o-mini` |
| DeepSeek | `https://api.deepseek.com/v1` | `deepseek-chat` / `deepseek-reasoner` | （可配第三方 VLM） |
| 阿里通义千问（DashScope） | `https://dashscope.aliyuncs.com/compatible-mode/v1` | `qwen-plus` / `qwen-turbo` | `qwen-vl-max` / `qwen2.5-vl-7b-instruct` |
| 硅基流动（SiliconFlow） | `https://api.siliconflow.cn/v1` | `Qwen/Qwen2.5-7B-Instruct` | `Qwen/Qwen2.5-VL-7B-Instruct` |
| Google Gemini（OpenAI 兼容） | `https://generativelanguage.googleapis.com/v1beta/openai` | `gemini-2.5-flash` | `gemini-2.5-flash` |
| 局域网 Ollama / vLLM | `http://192.168.x.x:11434/v1` | `qwen2.5:7b`（免 `api_key`） | `qwen2.5vl:7b` |

---

## 2. 持久化配置文件（`/userdata/a7os/ai.conf`）

权限自动设为 `0600`，调用时通过临时 `0600` 的 `curl -K` 配置文件传递请求头，**`api_key` 永远不会出现在 `ps` 或 `/proc/<pid>/cmdline` 中**。

```ini
base_url=https://api.openai.com/v1
api_key=sk-xxxxxxxx
model=gpt-4o-mini
vision_model=
tts_model=tts-1
tts_voice=alloy
system_prompt=你是运行在词典笔上的学习助手，请用简洁清晰的中文回答，数学公式使用标准 LaTeX。
temperature=0.3
max_tokens=1024
stream=1
timeout_sec=45
connect_timeout_sec=10
insecure_tls=0
proxy=
extra_header=
```

> **90 MiB 内存与图片优化保护**：当 `image_path` 指向词典笔扫描生成的高分辨率 8-bit 灰度 PNG（如 `3858×2400`，未压缩 8.9 MB）或 PGM 时，`hal_ai.c` 会自动将长边缩放至 `max_image_dim`（默认 `1280px`）并动态加载板端 `libz.so.1` 做 Sub-Filter + Deflate 压缩（通常缩至 **120~250 KB**），再 Base64 编码进 `data:image/png;base64,...`，大幅降低内存峰值、流量与视觉 Token 成本。

---

## 3. C SDK 快速上手（`include/a7os/ai.h`）

### 3.1 流式问答（适合 LVGL 界面实时吐字 + 支持按返回键中止）

```c
#include "a7os/ai.h"

static volatile bool g_stop_req = false;

static bool on_token(const a7_ai_delta_t *d, void *ud) {
    (void)ud;
    if (g_stop_req) return false; /* 返回 false 立即终止 curl 子进程，无僵尸进程 */
    if (d->reasoning_content[0]) {
        /* 可选：灰色小字展示思考过程（DeepSeek-R1 / QwQ） */
    }
    if (d->content[0]) {
        /* 增量追加到 LVGL 文本框 */
        printf("%s", d->content);
        fflush(stdout);
    }
    return true;
}

void demo_ask(void) {
    a7_ai_config_t cfg;
    a7_ai_config_load(A7OS_AI_CONF_PATH, &cfg);

    a7_ai_result_t res;
    if (a7_ai_ask(&cfg, NULL, "用两句话解释牛顿第二定律", NULL, on_token, NULL, &res)) {
        printf("\n[完成 %ums, 首字 %ums, tokens=%d]\n",
               res.elapsed_ms, res.first_token_ms, res.total_tokens);
    } else {
        fprintf(stderr, "失败: %s\n", res.error);
    }
    a7_ai_result_free(&res);
}
```

### 3.2 多轮上下文对话（`a7_ai_chat_t`）

```c
a7_ai_chat_t *chat = a7_ai_chat_create(NULL, "你是严谨耐心的初中数学老师。");
a7_ai_chat_set_max_turns(chat, 8); /* 自动滑动窗口保留最近 8 轮 */

a7_ai_result_t r1, r2;
a7_ai_chat_send(chat, "解方程 x^2 - 5x + 6 = 0", NULL, on_token, NULL, &r1);
a7_ai_result_free(&r1);

/* 追问自动携带上一轮上下文 */
a7_ai_chat_send(chat, "如果用配方法怎么做？", NULL, on_token, NULL, &r2);
a7_ai_result_free(&r2);

a7_ai_chat_destroy(chat);
```

### 3.3 扫题数据包直连多模态讲题（Scan -> VLM / LLM）

```c
/* 将 a7_scan_session_finalize() 产出的 bundle_json_path 直接送入 AI：
 * 自动读取 latex_text + 压缩后的拼图 PNG（含右对齐下部几何配图），并可附带语音追问 */
a7_ai_result_t res;
a7_ai_ask_study_bundle(NULL,
                       "/userdisk/a7os/scans/scan_20261229_023045_002.json",
                       "请一步步讲解这道题，并总结易错点",
                       true, /* include_image */
                       on_token, NULL, &res);
a7_ai_result_free(&res);
```

### 3.4 结构化 JSON 输出（适合词典释义 / 错题归类 / 评分卡）

```c
a7_ai_message_t m = { .role = A7_AI_ROLE_USER, .content = "解释单词 serendipity，返回JSON含phonetic,cn,example" };
a7_ai_request_t req;
a7_ai_request_init(&req);
req.messages = &m;
req.message_count = 1;
req.stream = 0;
req.response_format = A7_AI_RESP_JSON_OBJECT; /* 或 A7_AI_RESP_JSON_SCHEMA */

a7_ai_result_t res;
a7_ai_chat_complete(NULL, &req, NULL, NULL, &res);
/* res.content 为严格合法的 JSON 字符串 */
a7_ai_result_free(&res);
```

### 3.5 AI 语音播报闭环（ASR + LLM + TTS）

```c
char err[256];
if (a7_ai_tts_to_file(NULL, "这道题的答案是 x 等于 2 或 3。", NULL, "wav",
                      "/tmp/ai_reply.wav", err, sizeof(err))) {
    a7_audio_play_wav("/tmp/ai_reply.wav");
}
```

---

## 4. 命令行工具速查（`/usr/bin/a7-ai`）

```bash
# 1. 查看当前配置状态（API Key 自动脱敏显示）
a7-ai --status

# 2. 持久化写入服务商配置（示例：DeepSeek / 硅基流动 / 通义千问 / 局域网 Ollama）
a7-ai --set-config \
  --base-url https://api.siliconflow.cn/v1 \
  --api-key sk-your-key \
  --model Qwen/Qwen2.5-7B-Instruct \
  --vision-model Qwen/Qwen2.5-VL-7B-Instruct

# 3. 测试连通性与拉取模型列表
a7-ai --ping

# 4. 流式问答（支持 --show-reasoning 显示思考链，--json-out 供脚本解析）
a7-ai --ask "什么是勾股定理？" --show-reasoning

# 5. 图文多模态问答（自动压缩缩放高分辨率扫图 PNG）
a7-ai --ask "请核对图中所有条目并提炼要点" --image /userdisk/a7os/scans/scan_20261229_022931_001.png

# 6. 直接对扫描生成的搜题数据包提问
a7-ai --study /userdisk/a7os/scans/scan_20261229_022931_001.json --question "帮我总结背诵口诀"

# 7. 文本转语音并保存 WAV
a7-ai --tts "你好，词典笔 AI 助手已就绪。" /tmp/ai_tts.wav
```
