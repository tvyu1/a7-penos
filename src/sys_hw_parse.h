#ifndef A7_SYS_HW_PARSE_H
#define A7_SYS_HW_PARSE_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t total;
    uint64_t idle;
} a7_cpu_sample_t;

typedef struct {
    uint32_t mem_total_kb;
    uint32_t mem_avail_kb;
    uint32_t swap_total_kb;
    uint32_t swap_free_kb;
} a7_mem_info_t;

typedef struct {
    int capacity_pct;
    int voltage_mv;
    int temp_deci_c;
    bool charging;
    bool usb_online;
    char status[24];
} a7_battery_info_t;

typedef struct {
    char active_slot;       /* 'a', 'b', or '?' */
    int slot_a_priority;
    int slot_a_tries;
    int slot_a_successful;
    int slot_b_priority;
    int slot_b_tries;
    int slot_b_successful;
    bool valid;
} a7_slot_info_t;

#define A7_APP_PERM_SCANNER (1u << 0)
#define A7_APP_PERM_OCR     (1u << 1)
#define A7_APP_PERM_AUDIO   (1u << 2)
#define A7_APP_PERM_ASR     (1u << 3)
#define A7_APP_PERM_NET     (1u << 4)

typedef struct {
    char     id[48];
    char     name[64];
    char     version[24];
    char     author[48];
    char     description[96];
    char     exec_path[256];
    char     cwd[256];
    char     icon[16];
    uint32_t color_hex;
    uint32_t permissions;
    int      api_version;
} a7_app_manifest_t;

bool a7_parse_proc_stat(const char *text, a7_cpu_sample_t *out);
int  a7_calc_cpu_percent(a7_cpu_sample_t prev, a7_cpu_sample_t cur);
bool a7_parse_rknpu_load(const char *text, int *out_pct);
bool a7_parse_meminfo(const char *text, a7_mem_info_t *out);
bool a7_parse_battery_uevent(const char *text, a7_battery_info_t *out);
bool a7_parse_cmdline_slot(const char *cmdline, char *out_slot);
bool a7_parse_update_engine_display(const char *text, a7_slot_info_t *out);
bool a7_parse_app_manifest(const char *json_text, a7_app_manifest_t *out);

#define A7_AVB_AB_DATA_SIZE 32
#define A7_AVB_AB_MISC_OFFSET 0x800u

uint32_t a7_avb_ab_crc32(const uint8_t *data, unsigned int len);
bool a7_avb_ab_verify(const uint8_t buf[A7_AVB_AB_DATA_SIZE]);
bool a7_avb_ab_set_active(uint8_t buf[A7_AVB_AB_DATA_SIZE], char slot);
#endif
