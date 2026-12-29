#include "a7os/asr.h"
#include "asr_parse.h"
#include "asr_youdao_ws.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define A7_CA_CERT_PATH "/etc/ssl/certs/ca-certificates.crt"

static uint64_t asr_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static bool run_cmd_capture(char *const argv[], char *out, size_t out_sz, int *exit_code) {
    if (out && out_sz > 0) out[0] = '\0';
    if (exit_code) *exit_code = -1;

    int pipefd[2];
    if (pipe(pipefd) != 0) return false;

    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }

    if (pid == 0) {
        close(pipefd[0]);
        (void)dup2(pipefd[1], STDOUT_FILENO);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            (void)dup2(dn, STDIN_FILENO);
            (void)dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        if (pipefd[1] > STDERR_FILENO) close(pipefd[1]);
        execv(argv[0], argv);
        _exit(127);
    }

    close(pipefd[1]);
    size_t total = 0;
    if (out && out_sz > 1) {
        for (;;) {
            ssize_t n = read(pipefd[0], out + total, out_sz - 1 - total);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            total += (size_t)n;
            if (total + 1 >= out_sz) break;
        }
        out[total] = '\0';
    }
    close(pipefd[0]);

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(st)) {
        int code = WEXITSTATUS(st);
        if (exit_code) *exit_code = code;
        return code == 0;
    }
    return false;
}

bool a7_asr_config_load(const char *path, a7_asr_config_t *out) {
    if (!out) return false;
    a7_asr_config_defaults(out);
    const char *p = (path && path[0]) ? path : A7OS_ASR_CONF_PATH;
    FILE *fp = fopen(p, "rb");
    if (!fp) return false;
    char buf[2048];
    size_t n = fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    return a7_asr_config_parse(buf, out);
}

bool a7_asr_config_ensure_template(const char *path) {
    const char *p = (path && path[0]) ? path : A7OS_ASR_CONF_PATH;
    if (access(p, F_OK) == 0) {
        return true;
    }
    (void)mkdir("/userdata/a7os", 0755);
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    FILE *fp = fdopen(fd, "wb");
    if (!fp) {
        close(fd);
        return false;
    }
    fprintf(fp,
            "# A7-PenOS ASR (Speech-to-Text) Configuration\n"
            "# provider: youdao_ws (default native Slot-A cloud ASR) | openai_compat | hook | local_only\n"
            "provider=youdao_ws\n"
            "# Optional: override device SN (auto-detected from cmdline/MAC if empty)\n"
            "device_sn=\n"
            "auto_gain=1\n"
            "# Fallback OpenAI / Whisper / SiliconFlow / LAN server (when provider=openai_compat)\n"
            "url=https://api.siliconflow.cn/v1/audio/transcriptions\n"
            "api_key=\n"
            "model=FunAudioLLM/SenseVoiceSmall\n"
            "language=zh\n"
            "timeout_sec=15\n"
            "insecure_tls=0\n"
            "# Custom hook script receiving <wav_path> and printing UTF-8 text\n"
            "hook_cmd=/userdisk/a7os/bin/asr_hook.sh\n");
    return fclose(fp) == 0;
}

static void write_asr_curl_escaped(FILE *fp, const char *s) {
    fputc('"', fp);
    for (const char *p = s; p && *p; p++) {
        if (*p == '\r' || *p == '\n') continue;
        if (*p == '\\' || *p == '"') fputc('\\', fp);
        fputc(*p, fp);
    }
    fputc('"', fp);
}

static bool write_asr_curl_cfg(char *path_buf, size_t path_sz,
                               const a7_asr_config_t *local,
                               const char *wav_path) {
    if (local->api_key[0] != '\0') {
        for (const char *p = local->api_key; *p; p++) {
            if (*p == '\r' || *p == '\n') {
                return false;
            }
        }
    }
    const char *tmpl = "/tmp/.a7asr_cfg_XXXXXX";
    if (strlen(tmpl) + 1u > path_sz) return false;
    strcpy(path_buf, tmpl);
    int fd = mkstemp(path_buf);
    if (fd < 0) return false;
    if (fchmod(fd, 0600) != 0) {
        close(fd);
        (void)unlink(path_buf);
        return false;
    }
    FILE *fp = fdopen(fd, "wb");
    if (!fp) {
        close(fd);
        (void)unlink(path_buf);
        return false;
    }

    fprintf(fp, "silent\nshow-error\nmax-time = %d\n",
            local->timeout_sec > 0 ? local->timeout_sec : 15);
    if (local->insecure_tls) {
        fprintf(fp, "insecure\n");
    } else if (strncmp(local->url, "https://", 8) == 0 &&
               access(A7_CA_CERT_PATH, R_OK) == 0) {
        fprintf(fp, "cacert = \"%s\"\n", A7_CA_CERT_PATH);
    }
    if (local->api_key[0] != '\0') {
        char auth_hdr[220];
        snprintf(auth_hdr, sizeof(auth_hdr), "Authorization: Bearer %s", local->api_key);
        fprintf(fp, "header = ");
        write_asr_curl_escaped(fp, auth_hdr);
        fputc('\n', fp);
    }
    char file_arg[300];
    snprintf(file_arg, sizeof(file_arg), "file=@%s", wav_path);
    fprintf(fp, "form = ");
    write_asr_curl_escaped(fp, file_arg);
    fputc('\n', fp);
    if (local->model[0] != '\0') {
        char model_arg[120];
        snprintf(model_arg, sizeof(model_arg), "model=%s", local->model);
        fprintf(fp, "form = ");
        write_asr_curl_escaped(fp, model_arg);
        fputc('\n', fp);
    }
    if (local->language[0] != '\0' && strcmp(local->language, "auto") != 0) {
        char lang_arg[32];
        snprintf(lang_arg, sizeof(lang_arg), "language=%s", local->language);
        fprintf(fp, "form = ");
        write_asr_curl_escaped(fp, lang_arg);
        fputc('\n', fp);
    }
    fprintf(fp, "url = ");
    write_asr_curl_escaped(fp, local->url);
    fputc('\n', fp);
    if (fclose(fp) != 0) {
        (void)unlink(path_buf);
        return false;
    }
    return true;
}

bool a7_asr_recognize_wav(const a7_asr_config_t *cfg,
                          const char *wav_path,
                          a7_asr_result_t *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));

    a7_asr_config_t local;
    if (cfg) {
        local = *cfg;
    } else {
        (void)a7_asr_config_load(A7OS_ASR_CONF_PATH, &local);
    }

    snprintf(out->provider_name, sizeof(out->provider_name), "%s",
             a7_asr_provider_name(local.provider));

    if (!wav_path || access(wav_path, R_OK) != 0) {
        snprintf(out->error, sizeof(out->error), "WAV 文件不存在");
        return false;
    }

    if (local.provider == A7_ASR_PROVIDER_LOCAL_ONLY) {
        out->unconfigured = true;
        snprintf(out->error, sizeof(out->error),
                 "当前为仅录音模式，可点回放试听或编辑 /userdata/a7os/asr.conf");
        return false;
    }

    if (local.provider == A7_ASR_PROVIDER_YOUDAO_WS) {
        return a7_asr_youdao_ws_recognize_wav(&local, wav_path, out);
    }

    uint64_t t0 = asr_now_ms();
    size_t resp_sz = 4096u;
    char *resp = (char *)malloc(resp_sz);
    if (!resp) {
        snprintf(out->error, sizeof(out->error), "内存不足");
        return false;
    }
    resp[0] = '\0';
    int exit_code = -1;

    if (local.provider == A7_ASR_PROVIDER_HOOK) {
        if (access(local.hook_cmd, X_OK) != 0) {
            out->unconfigured = true;
            snprintf(out->error, sizeof(out->error),
                     "Hook 脚本不存在或不可执行: %.96s", local.hook_cmd);
            free(resp);
            return false;
        }
        char *argv[] = { local.hook_cmd, (char *)wav_path, NULL };
        bool ok = run_cmd_capture(argv, resp, resp_sz, &exit_code);
        out->elapsed_ms = (uint32_t)(asr_now_ms() - t0);
        if (!ok) {
            snprintf(out->error, sizeof(out->error), "Hook 执行失败 (rc=%d)", exit_code);
            free(resp);
            return false;
        }
        a7_asr_clean_text(resp);
        snprintf(out->text, sizeof(out->text), "%.*s", (int)(sizeof(out->text) - 1u), resp);
        free(resp);
        out->ok = out->text[0] != '\0';
        if (!out->ok) {
            snprintf(out->error, sizeof(out->error), "Hook 未返回识别文字");
        }
        return out->ok;
    }

    /* OpenAI / Whisper compatible multipart HTTP/HTTPS API */
    if (!a7_asr_config_is_ready(&local)) {
        out->unconfigured = true;
        snprintf(out->error, sizeof(out->error),
                 "未配置 API Key，已保存录音；可回放或配置 /userdata/a7os/asr.conf");
        free(resp);
        return false;
    }

    if (access("/usr/bin/curl", X_OK) != 0) {
        snprintf(out->error, sizeof(out->error), "缺少 /usr/bin/curl");
        free(resp);
        return false;
    }

    char cfg_path[64] = {0};
    if (!write_asr_curl_cfg(cfg_path, sizeof(cfg_path), &local, wav_path)) {
        snprintf(out->error, sizeof(out->error), "写入 curl 配置文件失败");
        free(resp);
        return false;
    }

    char *argv[] = { (char *)"/usr/bin/curl", (char *)"-K", cfg_path, NULL };
    bool ran = run_cmd_capture(argv, resp, resp_sz, &exit_code);
    (void)unlink(cfg_path);
    out->elapsed_ms = (uint32_t)(asr_now_ms() - t0);
    if (!ran) {
        snprintf(out->error, sizeof(out->error), "网络请求失败 (curl=%d)", exit_code);
        free(resp);
        return false;
    }

    bool ok = a7_asr_parse_json_response(resp, out->text, sizeof(out->text),
                                         out->error, sizeof(out->error));
    free(resp);
    if (!ok) {
        return false;
    }
    out->ok = out->text[0] != '\0';
    if (!out->ok && out->error[0] == '\0') {
        snprintf(out->error, sizeof(out->error), "未识别到语音内容");
    }
    return out->ok;
}
