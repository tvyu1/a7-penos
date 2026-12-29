/*
 * A7-PenOS Deterministic Pure-C Fuzz & Stress Harness (ASan + UBSan + LSan)
 *
 * Strictly C11, ZERO <ctype.h> dependency (uClibc-ng safe).
 * Exercises all pure-C parsers, evaluators, IME, dictionary, and JSON loaders
 * with seeded deterministic xorshift64* mutations, adversarial nesting,
 * truncated UTF-8, NUL-adjacent edge cases, and corrupted disk JSON files.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "a7os/ai.h"
#include "a7os/asr.h"
#include "a7os/calc_eval.h"
#include "a7os/clipboard.h"
#include "a7os/dict.h"
#include "a7os/notes.h"
#include "a7os/notify.h"
#include "a7os/ocr.h"
#include "a7os/pinyin.h"
#include "a7os/scan_session.h"
#include "a7os/srs.h"
#include "asr_parse.h"
#include "ocr_parse.h"
#include "sys_hw_parse.h"
#include "sys_ipc_parse.h"
#include "sys_wifi_parse.h"

#define FUZZ_ITERS_PER_TARGET 2000u
#define FUZZ_JSON_FILE_ROUNDS 200u
#define FUZZ_BUF_CAP          512u

static uint64_t g_rng_state = 0xA7052026ULL;

static uint64_t rng_u64(void) {
    uint64_t x = g_rng_state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    g_rng_state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static uint32_t rng_range(uint32_t bound) {
    if (bound == 0u) return 0u;
    return (uint32_t)(rng_u64() % (uint64_t)bound);
}

static const char *k_utf8_tokens[] = {
    "你好", "学习", "能力", "错题", "电量偏低", "×", "÷", "√", "π", "²", "³",
    "（", "）", "；", "、", "\xC3", "\xE4\xB8", "\xF0\x9F\x98", "\x80\xFF\xFE"
};

static const char *k_math_seeds[] = {
    "sin(30)+cos(60)*sqrt(16)-ln(e)",
    "2^3^2/(1+2*(3-4))+ans",
    "1e308*1e308-1/0+sqrt(-1)",
    "(x+1)/(y-2) = √(a²+b²) × π ÷ 3",
    "计算：3×(4+5)÷2=",
    "((((((((((1+2))))))))))"
};

static const char *k_json_seeds[] = {
    "{\"cmd\":\"clip.set\",\"text\":\"hello \\\"world\\\"\\nline2\",\"source\":\"app\"}",
    "{\"cmd\":\"notify.push\",\"title\":\"Alert\",\"body\":\"Body\",\"app\":\"sys\",\"level\":2}",
    "{\"choices\":[{\"message\":{\"content\":\"ok\",\"reasoning_content\":\"hmm\"},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":1,\"completion_tokens\":2,\"total_tokens\":3}}",
    "{\"error\":{\"message\":\"rate limit\"}}",
    "{\"result\":\"Recognized text\",\"text\":\"abc\",\"errorCode\":\"0\"}",
    "{\"action\":\"asrAudioResult\",\"data\":{\"result\":\"测试语音\"}}",
    "{\"version\":1,\"items\":[{\"text\":\"a\",\"source\":\"s\",\"timestamp\":123}]}",
    "{\"next_id\":5,\"items\":[{\"id\":1,\"timestamp\":10,\"level\":1,\"read\":false,\"app\":\"a\",\"title\":\"t\",\"body\":\"b\"}]}",
    "{\"cards\":[{\"word\":\"ability\",\"ease\":2.5,\"interval\":6,\"reps\":2,\"due_day\":100}]}",
    "{\"id\":\"a7_fuzz\",\"tag\":\"错题\",\"title\":\"T\",\"front\":\"F\",\"back\":\"B\",\"mastered\":true}"
};

static const char *k_sse_seeds[] = {
    "data: {\"choices\":[{\"delta\":{\"content\":\"Hi\"}}]}\n\n",
    "data: {\"choices\":[{\"delta\":{\"reasoning_content\":\"Think\"},\"finish_reason\":\"stop\"}]}\n\n",
    "data: [DONE]\n\n",
    ": keep-alive\n\ndata: {broken}\n\n"
};

static const char *k_sys_seeds[] = {
    "MemTotal:        92160 kB\nMemFree:         12345 kB\nMemAvailable:    45678 kB\nSwapTotal:           0 kB\nSwapFree:            0 kB\n",
    "bssid / frequency / signal level / flags / ssid\naa:bb:cc:dd:ee:ff\t2412\t-45\t[WPA2-PSK-CCMP][ESS]\tMyWiFi\\xe4\\xb8\\xad\\xe6\\x96\\x87\n",
    "wpa_state=COMPLETED\nssid=Test\\x20Net\nip_address=192.168.1.42\n"
};

static const char *k_dict_py_seeds[] = {
    "nihao", "xuexi", "zh", "zhuang", "lv", "nv", "cuotiben", "nh", "ct",
    "ability", "CHILDREN", "running", "bought", "studies", "unbelievable",
    "能力", "学习", "   能力   ", "学", "错题", "词典"
};

/* Mutate a string buffer in-place with bitflips, insertions, truncation, nesting, or UTF-8. */
static size_t mutate_buf(char *buf, size_t cap, size_t len) {
    if (cap < 2u) return 0u;
    if (len >= cap) len = cap - 1u;

    uint32_t ops = 1u + rng_range(5u);
    for (uint32_t op = 0u; op < ops; op++) {
        uint32_t kind = rng_range(7u);
        if (kind == 0u && len > 0u) {
            /* Random byte overwrite (printable, control, high-bit, or NUL-adjacent) */
            size_t pos = rng_range((uint32_t)len);
            uint32_t ctype = rng_range(4u);
            if (ctype == 0u) buf[pos] = (char)(0x20u + rng_range(95u));
            else if (ctype == 1u) buf[pos] = (char)(1u + rng_range(31u));
            else if (ctype == 2u) buf[pos] = (char)(0x80u + rng_range(128u));
            else buf[pos] = "\"\\{}[],:()+-*/^%= \t\r\n"[rng_range(21u)];
        } else if (kind == 1u && len + 1u < cap) {
            /* Insert punctuation or escape storm */
            size_t pos = (len > 0u) ? rng_range((uint32_t)len) : 0u;
            size_t run = 1u + rng_range(12u);
            if (len + run >= cap) run = cap - 1u - len;
            char ch = "({[\\\"\n\t/)*+-^"[rng_range(13u)];
            memmove(buf + pos + run, buf + pos, len - pos);
            memset(buf + pos, (unsigned char)ch, run);
            len += run;
        } else if (kind == 2u && len > 1u) {
            /* Truncate at random point */
            len = rng_range((uint32_t)len);
        } else if (kind == 3u) {
            /* Inject valid or malformed UTF-8 token */
            const char *tok = k_utf8_tokens[rng_range((uint32_t)(sizeof(k_utf8_tokens) / sizeof(k_utf8_tokens[0])))];
            size_t tlen = strlen(tok);
            if (len + tlen < cap) {
                size_t pos = (len > 0u) ? rng_range((uint32_t)len) : 0u;
                memmove(buf + pos + tlen, buf + pos, len - pos);
                memcpy(buf + pos, tok, tlen);
                len += tlen;
            }
        } else if (kind == 4u && len > 2u) {
            /* Delete a slice */
            size_t p0 = rng_range((uint32_t)len);
            size_t del = 1u + rng_range((uint32_t)(len - p0));
            memmove(buf + p0, buf + p0 + del, len - (p0 + del));
            len -= del;
        } else if (kind == 5u && len > 0u && len * 2u < cap) {
            /* Duplicate buffer to stress length / repetition limits */
            memcpy(buf + len, buf, len);
            len *= 2u;
        } else if (kind == 6u && len > 0u) {
            /* Embedded NUL inside raw byte stream (safe for C-string callers & length callers) */
            buf[rng_range((uint32_t)len)] = '\0';
        }
    }
    buf[len] = '\0';
    return len;
}

/* Generate diverse fuzz input: empty, adversarial nesting, raw random, or mutated seed. */
static size_t gen_fuzz_input(char *buf, size_t cap,
                             const char *const *seeds, size_t seed_count,
                             uint32_t iter) {
    memset(buf, 0, cap);
    if (iter == 0u) {
        return 0u; /* empty string */
    }
    if (iter == 1u) {
        /* Deeply nested parentheses */
        size_t depth = 120u;
        size_t p = 0u;
        for (size_t i = 0u; i < depth && p + 2u < cap; i++) buf[p++] = '(';
        if (p + 2u < cap) buf[p++] = '1';
        for (size_t i = 0u; i < depth && p + 1u < cap; i++) buf[p++] = ')';
        buf[p] = '\0';
        return p;
    }
    if (iter == 2u) {
        /* Deeply nested JSON objects/arrays */
        size_t depth = 100u;
        size_t p = 0u;
        for (size_t i = 0u; i < depth && p + 4u < cap; i++) {
            buf[p++] = '{';
            buf[p++] = '"';
            buf[p++] = 'a';
            buf[p++] = '"';
            if (p + 1u < cap) buf[p++] = ':';
        }
        if (p + 2u < cap) buf[p++] = '0';
        for (size_t i = 0u; i < depth && p + 1u < cap; i++) buf[p++] = '}';
        buf[p] = '\0';
        return p;
    }
    if (iter == 3u) {
        /* Backslash & quote storm */
        size_t n = cap - 1u;
        for (size_t i = 0u; i < n; i++) {
            buf[i] = (i & 1u) ? '\\' : '"';
        }
        buf[n] = '\0';
        return n;
    }
    if (iter == 4u) {
        /* Deeply nested Unicode radicals */
        size_t p = 0u;
        for (size_t i = 0u; i < 64u && p + 4u < cap; i++) {
            memcpy(buf + p, "\xE2\x88\x9A(", 4u);
            p += 4u;
        }
        if (p + 2u < cap) buf[p++] = '9';
        for (size_t i = 0u; i < 64u && p + 1u < cap; i++) buf[p++] = ')';
        buf[p] = '\0';
        return p;
    }

    uint32_t mode = rng_range(10u);
    if (mode < 6u && seeds && seed_count > 0u) {
        const char *s = seeds[rng_range((uint32_t)seed_count)];
        size_t slen = strlen(s);
        if (slen >= cap) slen = cap - 1u;
        memcpy(buf, s, slen);
        buf[slen] = '\0';
        return mutate_buf(buf, cap, slen);
    }

    /* Fully random bytes (mix of ASCII, symbols, high-bit UTF-8) */
    size_t len = rng_range((uint32_t)(cap - 1u));
    for (size_t i = 0u; i < len; i++) {
        uint32_t pick = rng_range(10u);
        if (pick < 5u) {
            buf[i] = (char)(0x20u + rng_range(95u));
        } else if (pick < 8u) {
            buf[i] = (char)(0x80u + rng_range(128u));
        } else {
            buf[i] = (char)(1u + rng_range(31u));
        }
    }
    buf[len] = '\0';
    return len;
}

static bool fuzz_sse_cb(const a7_ai_delta_t *delta, void *ud) {
    (void)delta;
    uint32_t *calls = (uint32_t *)ud;
    if (calls) (*calls)++;
    return (!calls || *calls < 32u);
}

int main(void) {
    char buf[FUZZ_BUF_CAP];
    uint32_t total_inputs = 0u;

    /* Heap-allocate larger scratch structs to keep stack lean */
    a7_dict_entry_t  *dict_out   = (a7_dict_entry_t *)calloc(8u, sizeof(*dict_out));
    a7_clip_item_t   *clip_out   = (a7_clip_item_t *)calloc(A7_CLIP_MAX_ITEMS, sizeof(*clip_out));
    a7_notify_item_t *notify_out = (a7_notify_item_t *)calloc(A7_NOTIFY_MAX_ITEMS, sizeof(*notify_out));
    a7_srs_deck_t    *srs_deck   = (a7_srs_deck_t *)calloc(1u, sizeof(*srs_deck));
    a7_note_t        *note_out   = (a7_note_t *)calloc(1u, sizeof(*note_out));
    a7_wifi_ap_t     *wifi_aps   = (a7_wifi_ap_t *)calloc(A7_WIFI_MAX_APS, sizeof(*wifi_aps));
    if (!dict_out || !clip_out || !notify_out || !srs_deck || !note_out || !wifi_aps) {
        fprintf(stderr, "fuzz: OOM\n");
        free(dict_out);
        free(clip_out);
        free(notify_out);
        free(srs_deck);
        free(note_out);
        free(wifi_aps);
        return 1;
    }

    /* 1. Calculator evaluator + OCR normalizer (2,000 iterations) */
    for (uint32_t i = 0u; i < FUZZ_ITERS_PER_TARGET; i++) {
        (void)gen_fuzz_input(buf, sizeof(buf), k_math_seeds,
                             sizeof(k_math_seeds) / sizeof(k_math_seeds[0]), i);
        double val = 0.0;
        char fmt[64];
        char err[128];
        double ans = ((i & 3u) == 0u) ? 0.0 : ((double)((int32_t)(rng_u64() & 0xFFFFu) - 32768) / 7.0);
        (void)a7_calc_eval_with_ans(buf, (i & 1u) != 0u, ans, &val, fmt, sizeof(fmt), err, sizeof(err));
        if ((i & 7u) == 0u) {
            char norm[256];
            (void)a7_calc_normalize_ocr(buf, norm, sizeof(norm));
        }
        total_inputs++;
    }

    /* 2. Scan math-to-LaTeX formatter (2,000 iterations) */
    for (uint32_t i = 0u; i < FUZZ_ITERS_PER_TARGET; i++) {
        (void)gen_fuzz_input(buf, sizeof(buf), k_math_seeds,
                             sizeof(k_math_seeds) / sizeof(k_math_seeds[0]), i);
        char lout[512];
        (void)a7_scan_math_to_latex(buf, lout, sizeof(lout), (i & 1u) != 0u);
        if ((i & 7u) == 0u) {
            char nout[256];
            (void)a7_scan_text_has_math(buf);
            (void)a7_scan_math_normalize(buf, nout, sizeof(nout));
        }
        total_inputs++;
    }

    /* 3. Pinyin IME query + associate + syllable check (2,000 iterations) */
    for (uint32_t i = 0u; i < FUZZ_ITERS_PER_TARGET; i++) {
        (void)gen_fuzz_input(buf, sizeof(buf), k_dict_py_seeds,
                             sizeof(k_dict_py_seeds) / sizeof(k_dict_py_seeds[0]), i);
        a7_pinyin_cand_t cands[16];
        size_t max_c = (i % 17u);
        (void)a7_pinyin_query(buf, cands, max_c);
        (void)a7_pinyin_associate(buf, cands, max_c);
        (void)a7_pinyin_is_syllable(buf);
        total_inputs++;
    }

    /* 4. Offline dictionary EN lookup, prefix search & CN reverse search (2,000 iterations) */
    for (uint32_t i = 0u; i < FUZZ_ITERS_PER_TARGET; i++) {
        (void)gen_fuzz_input(buf, sizeof(buf), k_dict_py_seeds,
                             sizeof(k_dict_py_seeds) / sizeof(k_dict_py_seeds[0]), i);
        a7_dict_entry_t de;
        char stem[64];
        size_t max_d = (i % 9u);
        (void)a7_dict_lookup(buf, &de, stem, sizeof(stem));
        (void)a7_dict_search_prefix(buf, dict_out, max_d);
        (void)a7_dict_search_cn(buf, dict_out, max_d);
        total_inputs++;
    }

    /* 5. IPC JSON request parser + path validator + JSON escaper (2,000 iterations) */
    for (uint32_t i = 0u; i < FUZZ_ITERS_PER_TARGET; i++) {
        (void)gen_fuzz_input(buf, sizeof(buf), k_json_seeds,
                             sizeof(k_json_seeds) / sizeof(k_json_seeds[0]), i);
        a7_ipc_req_t req;
        (void)a7_ipc_parse_request(buf, &req);
        (void)a7_ipc_is_safe_output_path(buf);
        char esc[256];
        a7_json_escape(buf, esc, sizeof(esc));
        total_inputs++;
    }

    /* 6. OpenAI chat JSON response parser + SSE streaming parser (2,000 iterations) */
    for (uint32_t i = 0u; i < FUZZ_ITERS_PER_TARGET; i++) {
        size_t len = gen_fuzz_input(buf, sizeof(buf), k_json_seeds,
                                    sizeof(k_json_seeds) / sizeof(k_json_seeds[0]), i);
        a7_ai_result_t ai_res;
        memset(&ai_res, 0, sizeof(ai_res));
        (void)a7_ai_parse_chat_json(buf, &ai_res);
        a7_ai_result_free(&ai_res);

        char aerr[128];
        (void)a7_ai_parse_error_json(buf, aerr, sizeof(aerr));

        size_t slen = gen_fuzz_input(buf, sizeof(buf), k_sse_seeds,
                                     sizeof(k_sse_seeds) / sizeof(k_sse_seeds[0]), i);
        uint32_t cb_calls = 0u;
        a7_ai_sse_t *sse = a7_ai_sse_create(fuzz_sse_cb, &cb_calls);
        if (sse) {
            /* Split across 2 chunks to stress incremental buffering */
            size_t split = (slen > 1u) ? (size_t)rng_range((uint32_t)slen) : slen;
            if (split > 0u) {
                (void)a7_ai_sse_feed(sse, buf, split);
            }
            if (slen > split) {
                (void)a7_ai_sse_feed(sse, buf + split, slen - split);
            }
            memset(&ai_res, 0, sizeof(ai_res));
            (void)a7_ai_sse_finish(sse, &ai_res);
            a7_ai_result_free(&ai_res);
            a7_ai_sse_destroy(sse);
        }
        (void)len;
        total_inputs++;
    }

    /* 7. OCR & ASR JSON / Youdao WS response parsers (2,000 iterations) */
    for (uint32_t i = 0u; i < FUZZ_ITERS_PER_TARGET; i++) {
        (void)gen_fuzz_input(buf, sizeof(buf), k_json_seeds,
                             sizeof(k_json_seeds) / sizeof(k_json_seeds[0]), i);
        char txt[256];
        char err[128];
        bool is_final = false;
        bool is_end = false;
        int end_code = 0;
        (void)a7_ocr_parse_json_response(buf, txt, sizeof(txt), err, sizeof(err));
        (void)a7_asr_parse_json_response(buf, txt, sizeof(txt), err, sizeof(err));
        (void)a7_asr_parse_youdao_ws_msg(buf, txt, sizeof(txt),
                                         &is_final, &is_end, &end_code,
                                         err, sizeof(err));
        total_inputs++;
    }

    /* 8. Hardware meminfo & Wi-Fi scan/status parsers (2,000 iterations) */
    for (uint32_t i = 0u; i < FUZZ_ITERS_PER_TARGET; i++) {
        (void)gen_fuzz_input(buf, sizeof(buf), k_sys_seeds,
                             sizeof(k_sys_seeds) / sizeof(k_sys_seeds[0]), i);
        a7_mem_info_t mem;
        memset(&mem, 0, sizeof(mem));
        (void)a7_parse_meminfo(buf, &mem);

        (void)a7_parse_wpa_scan_results(buf, wifi_aps, A7_WIFI_MAX_APS);

        a7_wifi_status_t wstat;
        memset(&wstat, 0, sizeof(wstat));
        (void)a7_parse_wpa_status(buf, &wstat);

        char ssid_dec[96];
        a7_wifi_unescape_ssid(buf, ssid_dec, sizeof(ssid_dec));
        total_inputs++;
    }

    /* 9. Corrupted-JSON file fuzzing across Clipboard, Notify, SRS & Notes (200 rounds) */
    const char *fuzz_file = "/tmp/a7_fuzz.json";
    for (uint32_t i = 0u; i < FUZZ_JSON_FILE_ROUNDS; i++) {
        size_t len = gen_fuzz_input(buf, sizeof(buf), k_json_seeds,
                                    sizeof(k_json_seeds) / sizeof(k_json_seeds[0]), i);
        FILE *fp = fopen(fuzz_file, "wb");
        if (fp) {
            if (len > 0u) {
                (void)fwrite(buf, 1u, len, fp);
            }
            fclose(fp);
        }
        (void)a7_clip_history_at(fuzz_file, clip_out, A7_CLIP_MAX_ITEMS);
        (void)a7_notify_list_at(fuzz_file, notify_out, A7_NOTIFY_MAX_ITEMS);
        a7_srs_deck_init(srs_deck);
        (void)a7_srs_load(fuzz_file, srs_deck);
        (void)a7_notes_load("/tmp", "a7_fuzz", note_out);
        total_inputs++;
    }
    (void)remove(fuzz_file);

    free(dict_out);
    free(clip_out);
    free(notify_out);
    free(srs_deck);
    free(note_out);
    free(wifi_aps);

    printf("FUZZ SUITE PASSED (%u inputs, 0 crashes/UB/leaks)\n", total_inputs);
    return 0;
}
