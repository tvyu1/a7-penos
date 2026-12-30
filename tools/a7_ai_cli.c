/*
 * a7-ai: Standalone Standard OpenAI-Compatible API CLI for A7-PenOS
 *
 * Examples:
 *   a7-ai --status
 *   a7-ai --set-config --base-url https://api.deepseek.com/v1 --api-key sk-... --model deepseek-chat
 *   a7-ai --ping
 *   a7-ai --models
 *   a7-ai --ask "用一句话解释勾股定理"
 *   a7-ai --ask "请讲解这道几何题" --image /userdisk/a7os/scans/scan_xxx.png
 *   a7-ai --study /userdisk/a7os/scans/scan_xxx.json --question "只给解题思路"
 *   a7-ai --tts "你好，欢迎使用词典笔" /tmp/tts.wav
 */
#include "a7os/ai.h"
#include "sys_ipc_parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    bool show_reasoning;
    bool in_reasoning;
    bool printed_any;
} cli_stream_ctx_t;

static bool on_cli_delta(const a7_ai_delta_t *d, void *ud) {
    cli_stream_ctx_t *ctx = (cli_stream_ctx_t *)ud;
    if (ctx->show_reasoning && d->reasoning_content && d->reasoning_content[0]) {
        if (!ctx->in_reasoning) {
            fputs("[思考]\n", stdout);
            ctx->in_reasoning = true;
        }
        fputs(d->reasoning_content, stdout);
        fflush(stdout);
        ctx->printed_any = true;
    }
    if (d->content && d->content[0]) {
        if (ctx->in_reasoning) {
            fputs("\n[回答]\n", stdout);
            ctx->in_reasoning = false;
        }
        fputs(d->content, stdout);
        fflush(stdout);
        ctx->printed_any = true;
    }
    return true;
}

static void print_usage(void) {
    printf("Usage:\n"
           "  a7-ai --status\n"
           "  a7-ai --set-config [--base-url URL] [--api-key KEY] [--model M] [--vision-model VM]\n"
           "                     [--tts-model TM] [--tts-voice V] [--system PROMPT]\n"
           "                     [--temperature T] [--max-tokens N] [--stream 0|1]\n"
           "                     [--timeout SEC] [--proxy URL] [--insecure-tls 0|1]\n"
           "  a7-ai --ping | --models\n"
           "  a7-ai --ask <prompt> [--image <path>] [--system <sys>] [--model <m>]\n"
           "                       [--stream | --no-stream] [--json-mode] [--show-reasoning]\n"
           "                       [--temperature T] [--max-tokens N] [--json-out]\n"
           "  a7-ai --study <bundle.json> [--question <q>] [--no-image] [--stream | --no-stream] [--json-out]\n"
           "  a7-ai --tts <text> <out.wav> [--voice <v>] [--format wav|mp3]\n");
}

static void print_result_json(const a7_ai_result_t *r) {
    char *esc_c = NULL, *esc_r = NULL;
    size_t clen = r->content ? strlen(r->content) : 0u;
    size_t rlen = r->reasoning_content ? strlen(r->reasoning_content) : 0u;
    esc_c = (char *)calloc(clen * 2u + 32u, 1);
    esc_r = (char *)calloc(rlen * 2u + 32u, 1);
    char esc_e[512] = {0};
    char esc_m[128] = {0};
    char esc_f[64] = {0};
    if (esc_c && r->content) a7_json_escape(r->content, esc_c, clen * 2u + 32u);
    if (esc_r && r->reasoning_content) a7_json_escape(r->reasoning_content, esc_r, rlen * 2u + 32u);
    a7_json_escape(r->error, esc_e, sizeof(esc_e));
    a7_json_escape(r->model_used, esc_m, sizeof(esc_m));
    a7_json_escape(r->finish_reason, esc_f, sizeof(esc_f));

    printf("{\"ok\":%s,\"http_status\":%d,\"elapsed_ms\":%u,\"first_token_ms\":%u,"
           "\"model\":\"%s\",\"finish_reason\":\"%s\","
           "\"usage\":{\"prompt_tokens\":%d,\"completion_tokens\":%d,\"total_tokens\":%d,"
           "\"prompt_cache_hit_tokens\":%d,\"prompt_cache_miss_tokens\":%d},"
           "\"content\":\"%s\",\"reasoning_content\":\"%s\",\"error\":\"%s\"}\n",
           r->ok ? "true" : "false",
           r->http_status, r->elapsed_ms, r->first_token_ms,
           esc_m, esc_f,
           r->prompt_tokens, r->completion_tokens, r->total_tokens,
           r->prompt_cache_hit_tokens, r->prompt_cache_miss_tokens,
           esc_c ? esc_c : "", esc_r ? esc_r : "", esc_e);
    free(esc_c);
    free(esc_r);
}

int main(int argc, char **argv) {
    const char *conf_path = A7OS_AI_CONF_PATH;
    bool mode_status = false, mode_set = false, mode_models = false;
    const char *ask_prompt = NULL;
    const char *study_path = NULL;
    const char *study_q = NULL;
    const char *image_path = NULL;
    const char *sys_override = NULL;
    const char *model_override = NULL;
    const char *tts_text = NULL;
    const char *tts_out = NULL;
    const char *tts_voice = NULL;
    const char *tts_fmt = "wav";

    int stream_flag = -1;
    bool json_mode = false;
    bool json_out = false;
    bool show_reasoning = false;
    bool study_include_img = true;
    float temp_override = -1.0f;
    int max_tok_override = -1;

    /* Set-config overrides */
    const char *set_url = NULL, *set_key = NULL, *set_model = NULL, *set_vmodel = NULL;
    const char *set_tts_m = NULL, *set_tts_v = NULL, *set_sys = NULL, *set_proxy = NULL;
    const char *set_hdr = NULL;
    int set_stream = -1, set_timeout = -1, set_max_tok = -1, set_insecure = -1;
    float set_temp = -99.0f;

    if (argc < 2) {
        print_usage();
        return 1;
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--conf") == 0 && i + 1 < argc) {
            conf_path = argv[++i];
        } else if (strcmp(argv[i], "--status") == 0) {
            mode_status = true;
        } else if (strcmp(argv[i], "--set-config") == 0) {
            mode_set = true;
        } else if (strcmp(argv[i], "--ping") == 0 || strcmp(argv[i], "--models") == 0) {
            mode_models = true;
        } else if (strcmp(argv[i], "--ask") == 0 && i + 1 < argc) {
            ask_prompt = argv[++i];
        } else if (strcmp(argv[i], "--study") == 0 && i + 1 < argc) {
            study_path = argv[++i];
        } else if (strcmp(argv[i], "--question") == 0 && i + 1 < argc) {
            study_q = argv[++i];
        } else if (strcmp(argv[i], "--no-image") == 0) {
            study_include_img = false;
        } else if (strcmp(argv[i], "--image") == 0 && i + 1 < argc) {
            image_path = argv[++i];
        } else if (strcmp(argv[i], "--system") == 0 && i + 1 < argc) {
            sys_override = argv[++i];
            set_sys = sys_override;
        } else if (strcmp(argv[i], "--model") == 0 && i + 1 < argc) {
            model_override = argv[++i];
            set_model = model_override;
        } else if (strcmp(argv[i], "--base-url") == 0 && i + 1 < argc) {
            set_url = argv[++i];
        } else if (strcmp(argv[i], "--api-key") == 0 && i + 1 < argc) {
            set_key = argv[++i];
        } else if (strcmp(argv[i], "--vision-model") == 0 && i + 1 < argc) {
            set_vmodel = argv[++i];
        } else if (strcmp(argv[i], "--tts-model") == 0 && i + 1 < argc) {
            set_tts_m = argv[++i];
        } else if (strcmp(argv[i], "--tts-voice") == 0 && i + 1 < argc) {
            set_tts_v = argv[++i];
        } else if (strcmp(argv[i], "--proxy") == 0 && i + 1 < argc) {
            set_proxy = argv[++i];
        } else if (strcmp(argv[i], "--extra-header") == 0 && i + 1 < argc) {
            set_hdr = argv[++i];
        } else if (strcmp(argv[i], "--timeout") == 0 && i + 1 < argc) {
            set_timeout = (int)strtol(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--insecure-tls") == 0 && i + 1 < argc) {
            set_insecure = (int)strtol(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--temperature") == 0 && i + 1 < argc) {
            temp_override = strtof(argv[++i], NULL);
            set_temp = temp_override;
        } else if (strcmp(argv[i], "--max-tokens") == 0 && i + 1 < argc) {
            max_tok_override = (int)strtol(argv[++i], NULL, 10);
            set_max_tok = max_tok_override;
        } else if (strcmp(argv[i], "--stream") == 0) {
            if (mode_set && i + 1 < argc && (argv[i + 1][0] == '0' || argv[i + 1][0] == '1')) {
                set_stream = (int)strtol(argv[++i], NULL, 10);
            } else {
                stream_flag = 1;
            }
        } else if (strcmp(argv[i], "--no-stream") == 0) {
            stream_flag = 0;
        } else if (strcmp(argv[i], "--json-mode") == 0) {
            json_mode = true;
        } else if (strcmp(argv[i], "--json-out") == 0) {
            json_out = true;
        } else if (strcmp(argv[i], "--show-reasoning") == 0) {
            show_reasoning = true;
        } else if (strcmp(argv[i], "--tts") == 0 && i + 2 < argc) {
            tts_text = argv[++i];
            tts_out = argv[++i];
        } else if (strcmp(argv[i], "--voice") == 0 && i + 1 < argc) {
            tts_voice = argv[++i];
        } else if (strcmp(argv[i], "--format") == 0 && i + 1 < argc) {
            tts_fmt = argv[++i];
        } else {
            print_usage();
            return 1;
        }
    }

    (void)a7_ai_config_ensure_template(conf_path);
    a7_ai_config_t cfg;
    (void)a7_ai_config_load(conf_path, &cfg);

    if (mode_set) {
        if (set_url) snprintf(cfg.base_url, sizeof(cfg.base_url), "%s", set_url);
        if (set_key) snprintf(cfg.api_key, sizeof(cfg.api_key), "%s", set_key);
        if (set_model) snprintf(cfg.model, sizeof(cfg.model), "%s", set_model);
        if (set_vmodel) snprintf(cfg.vision_model, sizeof(cfg.vision_model), "%s", set_vmodel);
        if (set_tts_m) snprintf(cfg.tts_model, sizeof(cfg.tts_model), "%s", set_tts_m);
        if (set_tts_v) snprintf(cfg.tts_voice, sizeof(cfg.tts_voice), "%s", set_tts_v);
        if (set_sys) snprintf(cfg.system_prompt, sizeof(cfg.system_prompt), "%s", set_sys);
        if (set_proxy) snprintf(cfg.proxy, sizeof(cfg.proxy), "%s", set_proxy);
        if (set_hdr) snprintf(cfg.extra_header, sizeof(cfg.extra_header), "%s", set_hdr);
        if (set_temp > -50.0f) cfg.temperature = set_temp;
        if (set_max_tok >= 0) cfg.max_tokens = set_max_tok;
        if (set_stream >= 0) cfg.stream = (set_stream != 0);
        if (set_timeout >= 5) cfg.timeout_sec = set_timeout;
        if (set_insecure >= 0) cfg.insecure_tls = (set_insecure != 0);

        if (!a7_ai_config_save(conf_path, &cfg)) {
            fprintf(stderr, "Failed to save %s\n", conf_path);
            return 2;
        }
        mode_status = true;
    }

    if (mode_status) {
        char masked[32];
        a7_ai_config_mask_key(cfg.api_key, masked, sizeof(masked));
        char ec[256], eu[512], em[160], ev[160], etm[160], etv[160], ep[320], ek[64];
        a7_json_escape(conf_path, ec, sizeof(ec));
        a7_json_escape(cfg.base_url, eu, sizeof(eu));
        a7_json_escape(masked, ek, sizeof(ek));
        a7_json_escape(cfg.model, em, sizeof(em));
        a7_json_escape(cfg.vision_model, ev, sizeof(ev));
        a7_json_escape(cfg.tts_model, etm, sizeof(etm));
        a7_json_escape(cfg.tts_voice, etv, sizeof(etv));
        a7_json_escape(cfg.proxy, ep, sizeof(ep));
        printf("{\"conf\":\"%s\",\"ready\":%s,\"base_url\":\"%s\",\"api_key\":\"%s\","
               "\"model\":\"%s\",\"vision_model\":\"%s\",\"tts_model\":\"%s\",\"tts_voice\":\"%s\","
               "\"stream\":%s,\"temperature\":%.3g,\"max_tokens\":%d,\"timeout_sec\":%d,"
               "\"proxy\":\"%s\",\"insecure_tls\":%s}\n",
               ec,
               a7_ai_config_is_ready(&cfg) ? "true" : "false",
               eu, ek, em, ev, etm, etv,
               cfg.stream ? "true" : "false",
               (double)cfg.temperature, cfg.max_tokens, cfg.timeout_sec,
               ep, cfg.insecure_tls ? "true" : "false");
        return 0;
    }

    if (mode_models) {
        a7_ai_model_list_t *ml = (a7_ai_model_list_t *)calloc(1, sizeof(*ml));
        if (!ml) {
            printf("{\"ok\":false,\"error\":\"out of memory\"}\n");
            return 1;
        }
        bool ok = a7_ai_list_models(&cfg, ml);
        printf("{\"ok\":%s,\"http_status\":%d,\"elapsed_ms\":%u,\"count\":%zu,\"models\":[",
               ok ? "true" : "false", ml->http_status, ml->elapsed_ms, ml->count);
        for (size_t i = 0; i < ml->count; i++) {
            char eid[192];
            a7_json_escape(ml->ids[i], eid, sizeof(eid));
            printf("%s\"%s\"", i > 0 ? "," : "", eid);
        }
        char esc_e[512] = {0};
        a7_json_escape(ml->error, esc_e, sizeof(esc_e));
        printf("],\"error\":\"%s\"}\n", esc_e);
        free(ml);
        return ok ? 0 : 1;
    }

    if (tts_text && tts_out) {
        char err[256] = {0};
        bool ok = a7_ai_tts_to_file(&cfg, tts_text, tts_voice, tts_fmt, tts_out, err, sizeof(err));
        if (ok) {
            char ep[512], ef[64];
            a7_json_escape(tts_out, ep, sizeof(ep));
            a7_json_escape(tts_fmt, ef, sizeof(ef));
            printf("{\"ok\":true,\"path\":\"%s\",\"format\":\"%s\"}\n", ep, ef);
            return 0;
        }
        char esc_e[512] = {0};
        a7_json_escape(err, esc_e, sizeof(esc_e));
        printf("{\"ok\":false,\"error\":\"%s\"}\n", esc_e);
        return 1;
    }

    if (study_path) {
        if (stream_flag >= 0) cfg.stream = (stream_flag != 0);
        if (model_override) snprintf(cfg.model, sizeof(cfg.model), "%s", model_override);
        if (model_override) snprintf(cfg.vision_model, sizeof(cfg.vision_model), "%s", model_override);
        cli_stream_ctx_t sctx = { show_reasoning, false, false };
        a7_ai_result_t *res = (a7_ai_result_t *)calloc(1, sizeof(*res));
        if (!res) return 1;
        bool ok = a7_ai_ask_study_bundle(&cfg, study_path, study_q, study_include_img,
                                         (!json_out && cfg.stream) ? on_cli_delta : NULL,
                                         &sctx, res);
        if (json_out) {
            print_result_json(res);
        } else {
            if (sctx.printed_any) putchar('\n');
            else if (ok && res->content) printf("%s\n", res->content);
            else fprintf(stderr, "Error: %s\n", res->error);
        }
        a7_ai_result_free(res);
        free(res);
        return ok ? 0 : 1;
    }

    if (ask_prompt) {
        a7_ai_message_t msgs[2];
        memset(msgs, 0, sizeof(msgs));
        size_t mc = 0;
        const char *sys = (sys_override && sys_override[0]) ? sys_override : cfg.system_prompt;
        if (sys && sys[0]) {
            msgs[mc].role = A7_AI_ROLE_SYSTEM;
            msgs[mc].content = sys;
            mc++;
        }
        msgs[mc].role = A7_AI_ROLE_USER;
        msgs[mc].content = ask_prompt;
        msgs[mc].image_path = image_path;
        mc++;

        a7_ai_request_t req;
        a7_ai_request_init(&req);
        req.messages = msgs;
        req.message_count = mc;
        req.model_override = model_override;
        req.stream = json_out ? 0 : stream_flag;
        req.temperature = temp_override;
        req.max_tokens = max_tok_override;
        if (json_mode) req.response_format = A7_AI_RESP_JSON_OBJECT;

        bool do_live_print = (!json_out) && ((req.stream < 0) ? cfg.stream : (req.stream != 0));
        cli_stream_ctx_t sctx = { show_reasoning, false, false };
        a7_ai_result_t *res = (a7_ai_result_t *)calloc(1, sizeof(*res));
        if (!res) return 1;
        bool ok = a7_ai_chat_complete(&cfg, &req, do_live_print ? on_cli_delta : NULL, &sctx, res);
        if (json_out) {
            print_result_json(res);
        } else {
            if (sctx.printed_any) putchar('\n');
            else if (ok && res->content) printf("%s\n", res->content);
            else fprintf(stderr, "Error: %s\n", res->error);
        }
        a7_ai_result_free(res);
        free(res);
        return ok ? 0 : 1;
    }

    print_usage();
    return 1;
}
