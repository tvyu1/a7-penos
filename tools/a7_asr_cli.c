/*
 * a7-asr: Standalone CLI for A7-PenOS ALSA recording & configurable ASR.
 */
#include "a7os/asr.h"
#include "a7os/audio.h"
#include "sys_ipc_parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(void) {
    fprintf(stderr,
            "Usage: a7-asr <option>\n"
            "  --status                      Print ASR config summary (redacted key)\n"
            "  --wav <file.wav>              Transcribe an existing WAV file\n"
            "  --record [ms] [out.wav]       Record 16kHz mono WAV and transcribe\n");
}

static void print_result_json(const a7_asr_result_t *res, const char *wav_path) {
    char *esc_txt = (char *)malloc(4096u);
    if (!esc_txt) {
        printf("{\"ok\":false,\"error\":\"out of memory\"}\n");
        return;
    }
    char esc_err[320], esc_wav[256];
    a7_json_escape(res->text, esc_txt, 4096u);
    a7_json_escape(res->error, esc_err, sizeof(esc_err));
    a7_json_escape(wav_path ? wav_path : "", esc_wav, sizeof(esc_wav));
    printf("{\"ok\":%s,\"unconfigured\":%s,\"provider\":\"%s\",\"elapsed_ms\":%u,"
           "\"wav\":\"%s\",\"text\":\"%s\",\"error\":\"%s\"}\n",
           res->ok ? "true" : "false",
           res->unconfigured ? "true" : "false",
           res->provider_name[0] ? res->provider_name : "unknown",
           res->elapsed_ms,
           esc_wav,
           esc_txt,
           esc_err);
    free(esc_txt);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        print_usage();
        return 2;
    }

    (void)a7_asr_config_ensure_template(A7OS_ASR_CONF_PATH);
    a7_asr_config_t cfg;
    (void)a7_asr_config_load(A7OS_ASR_CONF_PATH, &cfg);

    if (strcmp(argv[1], "--status") == 0) {
        char esc_url[320], esc_model[128], esc_lang[64];
        a7_json_escape(cfg.url, esc_url, sizeof(esc_url));
        a7_json_escape(cfg.model, esc_model, sizeof(esc_model));
        a7_json_escape(cfg.language, esc_lang, sizeof(esc_lang));
        printf("{\"ok\":true,\"provider\":\"%s\",\"ready\":%s,\"url\":\"%s\","
               "\"model\":\"%s\",\"language\":\"%s\",\"has_key\":%s}\n",
               a7_asr_provider_name(cfg.provider),
               a7_asr_config_is_ready(&cfg) ? "true" : "false",
               esc_url, esc_model, esc_lang,
               cfg.api_key[0] != '\0' ? "true" : "false");
        return 0;
    }

    if (strcmp(argv[1], "--wav") == 0 && argc >= 3) {
        a7_asr_result_t *res = (a7_asr_result_t *)calloc(1, sizeof(*res));
        if (!res) {
            printf("{\"ok\":false,\"error\":\"out of memory\"}\n");
            return 1;
        }
        bool ok = a7_asr_recognize_wav(&cfg, argv[2], res);
        print_result_json(res, argv[2]);
        free(res);
        return ok ? 0 : 1;
    }

    if (strcmp(argv[1], "--record") == 0) {
        long ms_raw = (argc >= 3) ? strtol(argv[2], NULL, 10) : 2500L;
        if (ms_raw < 100L) ms_raw = 100L;
        if (ms_raw > 120000L) ms_raw = 120000L;
        int ms = (int)ms_raw;
        const char *wav = (argc >= 4) ? argv[3] : "/tmp/a7_asr_rec.wav";
        if (!a7_audio_record_wav(wav, ms, 16000)) {
            printf("{\"ok\":false,\"error\":\"ALSA record failed\"}\n");
            return 1;
        }
        a7_asr_result_t *res = (a7_asr_result_t *)calloc(1, sizeof(*res));
        if (!res) {
            printf("{\"ok\":false,\"error\":\"out of memory\"}\n");
            return 1;
        }
        bool ok = a7_asr_recognize_wav(&cfg, wav, res);
        print_result_json(res, wav);
        free(res);
        return ok ? 0 : 1;
    }

    print_usage();
    return 2;
}
