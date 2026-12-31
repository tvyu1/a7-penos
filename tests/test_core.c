#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "hal_rotate.h"
#include "hal_gesture.h"
#include "a7os/scanner.h"
#include "a7os/audio.h"
#include "a7os/ocr.h"
#include "a7os/scan_session.h"
#include "a7os/asr.h"
#include "a7os/ai.h"
#include "a7os/ai_client_core.h"
#include "a7os/calc_eval.h"
#include "a7os/notes.h"
#include "a7os/dict.h"
#include "a7os/srs.h"
#include "a7os/pinyin.h"
#include "a7os/clipboard.h"
#include "a7os/notify.h"
#include "a7os/system.h"
#include "ocr_parse.h"
#include "asr_parse.h"
#include "sys_files.h"
#include "sys_hw_parse.h"
#include "sys_ipc_parse.h"
#include "sys_wifi_parse.h"

static uint16_t read_phys_px(const uint8_t *fb, uint32_t pitch, int px, int py) {
    uint16_t v = 0;
    memcpy(&v, fb + (size_t)py * pitch + (size_t)px * 2, sizeof(v));
    return v;
}

static void test_hal_rotate_corners_and_pitch(void) {
    const uint32_t pitch = 352; /* 176 px aligned instead of 172 * 2 = 344 */
    uint8_t *fb = (uint8_t *)calloc((size_t)A7_PHYS_H, pitch);
    uint16_t *src = (uint16_t *)calloc((size_t)A7_LOGICAL_W * A7_LOGICAL_H, sizeof(uint16_t));
    assert(fb && src);

    /* Fill sentinel pattern in padding bytes of every row to verify no padding corruption */
    for (int py = 0; py < A7_PHYS_H; py++) {
        memset(fb + (size_t)py * pitch + A7_PHYS_W * 2, 0xA5, pitch - A7_PHYS_W * 2);
    }

    /* Mark 4 logical corners */
    src[0 * A7_LOGICAL_W + 0] = 0x1111;       /* (0, 0) -> (0, 639) */
    src[0 * A7_LOGICAL_W + 639] = 0x2222;     /* (639, 0) -> (0, 0) */
    src[171 * A7_LOGICAL_W + 0] = 0x3333;     /* (0, 171) -> (171, 639) */
    src[171 * A7_LOGICAL_W + 639] = 0x4444;   /* (639, 171) -> (171, 0) */
    src[10 * A7_LOGICAL_W + 25] = 0x5678;     /* (25, 10) -> (10, 614) */

    hal_rotate_rgb565_270(src, 0, 0, A7_LOGICAL_W - 1, A7_LOGICAL_H - 1, fb, pitch);

    assert(read_phys_px(fb, pitch, 0, 639) == 0x1111);
    assert(read_phys_px(fb, pitch, 0, 0) == 0x2222);
    assert(read_phys_px(fb, pitch, 171, 639) == 0x3333);
    assert(read_phys_px(fb, pitch, 171, 0) == 0x4444);
    assert(read_phys_px(fb, pitch, 10, 614) == 0x5678);

    /* Verify padding bytes untouched */
    for (int py = 0; py < A7_PHYS_H; py++) {
        for (uint32_t b = A7_PHYS_W * 2; b < pitch; b++) {
            assert(fb[(size_t)py * pitch + b] == 0xA5);
        }
    }

    /* Sub-rect update test */
    uint16_t sub[3 * 2] = {
        0xAAAA, 0xBBBB, 0xCCCC,
        0xDDDD, 0xEEEE, 0xFFFF
    };
    hal_rotate_rgb565_270(sub, 100, 50, 102, 51, fb, pitch);
    assert(read_phys_px(fb, pitch, 50, 639 - 100) == 0xAAAA);
    assert(read_phys_px(fb, pitch, 50, 639 - 101) == 0xBBBB);
    assert(read_phys_px(fb, pitch, 50, 639 - 102) == 0xCCCC);
    assert(read_phys_px(fb, pitch, 51, 639 - 100) == 0xDDDD);
    assert(read_phys_px(fb, pitch, 51, 639 - 101) == 0xEEEE);
    assert(read_phys_px(fb, pitch, 51, 639 - 102) == 0xFFFF);

    /* Out-of-bounds clipping & invalid arguments safety (no crash / no OOB) */
    uint16_t oob[4 * 4];
    for (int i = 0; i < 16; i++) oob[i] = (uint16_t)(0x7000 + i);
    hal_rotate_rgb565_270(oob, -2, -2, 1, 1, fb, pitch);
    assert(read_phys_px(fb, pitch, 0, 639) == 0x700A); /* (x=0,y=0) is row 2 col 2 -> index 10 */
    assert(read_phys_px(fb, pitch, 1, 638) == 0x700F); /* (x=1,y=1) is row 3 col 3 -> index 15 */

    hal_rotate_rgb565_270(oob, 638, 170, 641, 173, fb, pitch);
    assert(read_phys_px(fb, pitch, 170, 1) == 0x7000); /* (638, 170) -> idx 0 */
    assert(read_phys_px(fb, pitch, 171, 0) == 0x7005); /* (639, 171) -> row 1 col 1 -> idx 5 */

    /* Degenerate / null inputs */
    hal_rotate_rgb565_270(NULL, 0, 0, 10, 10, fb, pitch);
    hal_rotate_rgb565_270(oob, 10, 10, 5, 5, fb, pitch);
    hal_rotate_rgb565_270(oob, -10, -10, -1, -1, fb, pitch);
    hal_rotate_rgb565_270(oob, 0, 0, 1, 1, fb, 100); /* pitch too small */

    free(src);
    free(fb);
}

static void test_proc_stat_and_cpu_percent(void) {
    const char *s1 =
        "cpu  1000 100 400 8000 500 0 0 0 0 0\n"
        "cpu0 1000 100 400 8000 500 0 0 0 0 0\n";
    const char *s2 =
        "cpu  1250 100 500 8600 550 0 0 0 0 0\n";

    a7_cpu_sample_t p1 = {0}, p2 = {0};
    assert(a7_parse_proc_stat(s1, &p1));
    assert(p1.total == 10000);
    assert(p1.idle == 8500);

    assert(a7_parse_proc_stat(s2, &p2));
    assert(p2.total == 11000);
    assert(p2.idle == 9150);

    /* dt = 1000, di = 650, busy = 350 -> 35% */
    assert(a7_calc_cpu_percent(p1, p2) == 35);

    /* Guard against zero / negative deltas */
    assert(a7_calc_cpu_percent(p1, p1) == 0);
    assert(a7_calc_cpu_percent(p2, p1) == 0);

    a7_cpu_sample_t full_busy_prev = { 100, 50 };
    a7_cpu_sample_t full_busy_cur  = { 200, 50 };
    assert(a7_calc_cpu_percent(full_busy_prev, full_busy_cur) == 100);

    a7_cpu_sample_t all_idle_prev = { 100, 50 };
    a7_cpu_sample_t all_idle_cur  = { 200, 150 };
    assert(a7_calc_cpu_percent(all_idle_prev, all_idle_cur) == 0);

    /* Invalid text */
    assert(!a7_parse_proc_stat("not a stat file\n", &p1));
    assert(!a7_parse_proc_stat(NULL, &p1));
}

static void test_meminfo(void) {
    const char *sample =
        "MemTotal:         115344 kB\n"
        "MemFree:           12340 kB\n"
        "MemAvailable:      61200 kB\n"
        "Buffers:            2048 kB\n"
        "SwapTotal:         65536 kB\n"
        "SwapFree:          60000 kB\n";

    a7_mem_info_t info;
    assert(a7_parse_meminfo(sample, &info));
    assert(info.mem_total_kb == 115344);
    assert(info.mem_avail_kb == 61200);
    assert(info.swap_total_kb == 65536);
    assert(info.swap_free_kb == 60000);

    /* Fallback to MemFree when MemAvailable absent */
    const char *fallback =
        "MemTotal:         115344 kB\n"
        "MemFree:           22000 kB\n";
    assert(a7_parse_meminfo(fallback, &info));
    assert(info.mem_total_kb == 115344);
    assert(info.mem_avail_kb == 22000);
    assert(info.swap_total_kb == 0);

    /* Missing MemTotal fails */
    assert(!a7_parse_meminfo("MemFree: 1000 kB\n", &info));
}

static void test_battery_uevent(void) {
    const char *rk816_charging =
        "POWER_SUPPLY_NAME=battery\n"
        "POWER_SUPPLY_STATUS=Charging\n"
        "POWER_SUPPLY_PRESENT=1\n"
        "POWER_SUPPLY_VOLTAGE_NOW=4126000\n"
        "POWER_SUPPLY_CURRENT_NOW=450000\n"
        "POWER_SUPPLY_CAPACITY=87\n"
        "POWER_SUPPLY_TEMP=230\n";

    a7_battery_info_t bat;
    assert(a7_parse_battery_uevent(rk816_charging, &bat));
    assert(bat.capacity_pct == 87);
    assert(bat.voltage_mv == 4126);
    assert(bat.temp_deci_c == 230);
    assert(bat.charging == true);
    assert(bat.usb_online == false);
    assert(strcmp(bat.status, "Charging") == 0);

    const char *rk816_full =
        "POWER_SUPPLY_STATUS=Full\n"
        "POWER_SUPPLY_VOLTAGE_NOW=4200000\n"
        "POWER_SUPPLY_CAPACITY=100\n"
        "POWER_SUPPLY_TEMP=245\n";
    assert(a7_parse_battery_uevent(rk816_full, &bat));
    assert(bat.capacity_pct == 100);
    assert(bat.voltage_mv == 4200);
    assert(bat.temp_deci_c == 245);
    assert(bat.charging == false);
    assert(strcmp(bat.status, "Full") == 0);

    assert(!a7_parse_battery_uevent("", &bat));
}

static void test_cmdline_and_update_engine_slots(void) {
    char slot = 0;

    assert(a7_parse_cmdline_slot("console=ttyFIQ0 androidboot.slot_suffix=_a root=/dev/mmcblk0p9", &slot));
    assert(slot == 'a');

    assert(a7_parse_cmdline_slot("console=ttyFIQ0 androidboot.slot_suffix=_b root=/dev/mmcblk0p10", &slot));
    assert(slot == 'b');

    /* Fallback to root=/dev/mmcblk0p9 / p10 */
    assert(a7_parse_cmdline_slot("console=ttyFIQ0 root=/dev/mmcblk0p9 rw", &slot));
    assert(slot == 'a');

    assert(a7_parse_cmdline_slot("console=ttyFIQ0 root=/dev/mmcblk0p10 rw", &slot));
    assert(slot == 'b');

    /* Boundary check: p90 must not match p9 */
    assert(!a7_parse_cmdline_slot("console=ttyFIQ0 root=/dev/mmcblk0p90 rw", &slot));
    assert(slot == '?');

    assert(!a7_parse_cmdline_slot("console=ttyFIQ0 quiet", &slot));
    assert(slot == '?');

    /* Exact live A7 update_engine --misc=display output */
    const char *ue_out =
        "LOG_INFO: *** update_engine: Version V1.3.0 ***.\n"
        "slot.[0]->priority = 15.\n"
        "slot.[0]->successful_boot = 0.\n"
        "slot.[0]->tries_remaining = 3.\n"
        "slot.[1]->priority = 14.\n"
        "slot.[1]->successful_boot = 1.\n"
        "slot.[1]->tries_remaining = 2.\n";

    a7_slot_info_t info;
    assert(a7_parse_update_engine_display(ue_out, &info));
    assert(info.valid == true);
    assert(info.active_slot == '?');
    assert(info.slot_a_priority == 15);
    assert(info.slot_a_successful == 0);
    assert(info.slot_a_tries == 3);
    assert(info.slot_b_priority == 14);
    assert(info.slot_b_successful == 1);
    assert(info.slot_b_tries == 2);

    /* Incomplete output returns false and valid == false */
    const char *ue_partial =
        "slot.[0]->priority = 15.\n"
        "slot.[0]->successful_boot = 0.\n";
    assert(!a7_parse_update_engine_display(ue_partial, &info));
    assert(info.valid == false);
}

static void test_wifi_parsers(void) {
    char buf[96];

    a7_wifi_unescape_ssid("\\xe4\\xb8\\xad\\xe6\\x96\\x87WiFi", buf, sizeof(buf));
    assert(strcmp(buf, "\xe4\xb8\xad\xe6\x96\x87WiFi") == 0); /* 中文WiFi */

    a7_wifi_unescape_ssid("A\\\\B\\\"C\\tD\\nE", buf, sizeof(buf));
    assert(strcmp(buf, "A\\B\"C\tD\nE") == 0);

    /* Hidden NUL-encoded SSID unescapes to empty string */
    a7_wifi_unescape_ssid("\\x00\\x00\\x00\\x00", buf, sizeof(buf));
    assert(buf[0] == '\0');

    const char *scan =
        "bssid / frequency / signal level / flags / ssid\n"
        "aa:bb:cc:dd:ee:01\t2412\t-72\t[WPA2-PSK-CCMP][ESS]\tOfficeNet\n"
        "aa:bb:cc:dd:ee:02\t2437\t-45\t[WPA2-PSK-CCMP][ESS]\t\\xe4\\xb8\\xad\\xe6\\x96\\x87WiFi\n"
        "aa:bb:cc:dd:ee:03\t2462\t-55\t[WPA2-PSK-CCMP][ESS]\tOfficeNet\n"
        "aa:bb:cc:dd:ee:04\t2412\t-38\t[ESS]\t\n"
        "aa:bb:cc:dd:ee:05\t2412\t-39\t[ESS]\t\\x00\\x00\\x00\n"
        "aa:bb:cc:dd:ee:06\t5180\t-60\t[ESS]\tCafe Open\n";

    a7_wifi_ap_t aps[A7_WIFI_MAX_APS];
    size_t n = a7_parse_wpa_scan_results(scan, aps, A7_WIFI_MAX_APS);
    assert(n == 3);

    /* Sorted descending by RSSI */
    assert(strcmp(aps[0].ssid, "\xe4\xb8\xad\xe6\x96\x87WiFi") == 0);
    assert(aps[0].rssi == -45);
    assert(aps[0].freq_mhz == 2437);
    assert(aps[0].secured == true);

    /* OfficeNet deduplicated keeping stronger -55 (freq 2462) */
    assert(strcmp(aps[1].ssid, "OfficeNet") == 0);
    assert(aps[1].rssi == -55);
    assert(aps[1].freq_mhz == 2462);
    assert(aps[1].secured == true);

    /* Open network */
    assert(strcmp(aps[2].ssid, "Cafe Open") == 0);
    assert(aps[2].rssi == -60);
    assert(aps[2].freq_mhz == 5180);
    assert(aps[2].secured == false);

    /* wpa_cli status */
    const char *st_ok =
        "bssid=aa:bb:cc:dd:ee:02\n"
        "freq=2437\n"
        "ssid=\\xe4\\xb8\\xad\\xe6\\x96\\x87WiFi\n"
        "id=0\n"
        "mode=station\n"
        "wpa_state=COMPLETED\n"
        "ip_address=192.168.1.42\n";
    a7_wifi_status_t st;
    assert(a7_parse_wpa_status(st_ok, &st));
    assert(st.connected == true);
    assert(strcmp(st.state, "COMPLETED") == 0);
    assert(strcmp(st.ssid, "\xe4\xb8\xad\xe6\x96\x87WiFi") == 0);
    assert(strcmp(st.ip, "192.168.1.42") == 0);

    const char *st_disc =
        "wpa_state=DISCONNECTED\n"
        "address=00:11:22:33:44:55\n";
    assert(a7_parse_wpa_status(st_disc, &st));
    assert(st.connected == false);
    assert(strcmp(st.state, "DISCONNECTED") == 0);
    assert(st.ssid[0] == '\0');
    assert(st.ip[0] == '\0');
}

static void test_app_manifest(void) {
    const char *valid_json =
        "{\n"
        "  \"id\": \"reader\",\n"
        "  \"name\": \"\\u9605\\u8bfb\\u5668 \\\"Pro\\\"\",\n"
        "  \"exec\": \"/oem/apps/reader/run.sh\",\n"
        "  \"cwd\": \"/oem/apps/reader\",\n"
        "  \"icon\": \"BK\"\n"
        "}\n";

    a7_app_manifest_t m;
    assert(a7_parse_app_manifest(valid_json, &m));
    assert(strcmp(m.id, "reader") == 0);
    assert(strcmp(m.name, "\xe9\x98\x85\xe8\xaf\xbb\xe5\x99\xa8 \"Pro\"") == 0);
    assert(strcmp(m.exec_path, "/oem/apps/reader/run.sh") == 0);
    assert(strcmp(m.cwd, "/oem/apps/reader") == 0);
    assert(strcmp(m.icon, "BK") == 0);

    /* Direct UTF-8 name, omitted cwd & icon, plus unknown nested fields */
    const char *minimal_json =
        "{\"extra\": {\"exec\": \"/wrong\"}, \"id\": \"calc\", "
        "\"name\": \"\xe8\xae\xa1\xe7\xae\x97\xe5\x99\xa8\", "
        "\"exec\": \"/usr/local/bin/calc\", \"ver\": 2}";
    assert(a7_parse_app_manifest(minimal_json, &m));
    assert(strcmp(m.id, "calc") == 0);
    assert(strcmp(m.name, "\xe8\xae\xa1\xe7\xae\x97\xe5\x99\xa8") == 0);
    assert(strcmp(m.exec_path, "/usr/local/bin/calc") == 0);
    assert(strcmp(m.cwd, "/usr/local/bin") == 0);
    assert(strcmp(m.icon, "") == 0);

    /* Reject missing exec */
    assert(!a7_parse_app_manifest("{\"id\":\"a\",\"name\":\"A\"}", &m));

    /* Reject relative exec path */
    assert(!a7_parse_app_manifest("{\"id\":\"a\",\"name\":\"A\",\"exec\":\"bin/app\"}", &m));

    /* Reject path traversal in exec */
    assert(!a7_parse_app_manifest("{\"id\":\"a\",\"name\":\"A\",\"exec\":\"/oem/../etc/passwd\"}", &m));
    assert(!a7_parse_app_manifest("{\"id\":\"a\",\"name\":\"A\",\"exec\":\"/oem/apps/..\"}", &m));

    /* Reject path traversal or relative cwd */
    assert(!a7_parse_app_manifest("{\"id\":\"a\",\"name\":\"A\",\"exec\":\"/bin/true\",\"cwd\":\"../tmp\"}", &m));
    assert(!a7_parse_app_manifest("{\"id\":\"a\",\"name\":\"A\",\"exec\":\"/bin/true\",\"cwd\":\"/tmp/../etc\"}", &m));

    /* Reject missing id or name */
    assert(!a7_parse_app_manifest("{\"id\":\"\",\"name\":\"A\",\"exec\":\"/bin/true\"}", &m));
    assert(!a7_parse_app_manifest("{\"id\":\"a\",\"name\":\"\",\"exec\":\"/bin/true\"}", &m));
}

static void test_avb_ab_metadata(void) {
    /* Exact 32-byte AvbABData captured from A7 misc.img @ 0x800 */
    uint8_t raw[A7_AVB_AB_DATA_SIZE] = {
        0x00, 0x41, 0x42, 0x30, 0x01, 0x00, 0x00, 0x00,
        0x0f, 0x03, 0x00, 0x00, 0x0e, 0x03, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x1a, 0xe5, 0x8d, 0x3e
    };

    assert(a7_avb_ab_crc32(raw, 28u) == 0x1ae58d3eu);
    assert(a7_avb_ab_verify(raw));

    /* Switch active slot to B -> slot0=(14,3,0), slot1=(15,3,0), valid CRC */
    assert(a7_avb_ab_set_active(raw, 'b'));
    assert(a7_avb_ab_verify(raw));
    assert(raw[8] == 14 && raw[9] == 3 && raw[10] == 0);
    assert(raw[12] == 15 && raw[13] == 3 && raw[14] == 0);

    /* Switch active slot back to A -> matches original backup bytes verbatim */
    assert(a7_avb_ab_set_active(raw, 'a'));
    assert(a7_avb_ab_verify(raw));
    assert(raw[8] == 15 && raw[9] == 3 && raw[10] == 0);
    assert(raw[12] == 14 && raw[13] == 3 && raw[14] == 0);
    assert(a7_avb_ab_crc32(raw, 28u) == 0x1ae58d3eu);

    /* Live device capture (slot0=(15,3,0), slot1=(15,3,0), last_boot=0) -> CRC 0xb48d1caf */
    uint8_t live_sample[A7_AVB_AB_DATA_SIZE] = {
        0x00, 0x41, 0x42, 0x30, 0x01, 0x00, 0x00, 0x00,
        0x0f, 0x03, 0x00, 0x00, 0x0f, 0x03, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0xb4, 0x8d, 0x1c, 0xaf
    };
    assert(a7_avb_ab_verify(live_sample));

    /* Corrupt byte -> verify & set_active must reject */
    live_sample[12] = 0x00;
    assert(!a7_avb_ab_verify(live_sample));
    assert(!a7_avb_ab_set_active(live_sample, 'b'));

    /* Invalid slot arg -> reject */
    assert(!a7_avb_ab_set_active(raw, 'c'));
}

static void test_pull_down_gesture(void) {
    a7_gesture_t g;
    a7_gesture_init(&g);
    int32_t off = 0;
    bool consume = false;

    /* Touch starting in middle of screen must NOT arm shade */
    assert(a7_gesture_feed(&g, true, 300, 80, &off, &consume) == A7_GESTURE_NONE);
    assert(!consume);
    assert(a7_gesture_feed(&g, true, 300, 140, &off, &consume) == A7_GESTURE_NONE);
    assert(!consume);
    assert(a7_gesture_feed(&g, false, 300, 140, &off, &consume) == A7_GESTURE_NONE);

    /* Horizontal drag in topbar must disarm shade */
    assert(a7_gesture_feed(&g, true, 100, 12, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, true, 180, 18, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, true, 180, 90, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, false, 180, 90, &off, &consume) == A7_GESTURE_NONE);

    /* Pull down from topbar past threshold -> DRAG then SNAP_OPEN */
    assert(a7_gesture_feed(&g, true, 320, 10, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, true, 322, 40, &off, &consume) == A7_GESTURE_SHADE_DRAG);
    assert(consume && off == 40);
    assert(a7_gesture_feed(&g, true, 322, 95, &off, &consume) == A7_GESTURE_SHADE_DRAG);
    assert(consume && off == 95);
    assert(a7_gesture_feed(&g, false, 322, 95, &off, &consume) == A7_GESTURE_SHADE_OPEN);
    assert(consume && g.shade_open && off == A7_SHADE_FULL_H);

    /* Swipe up from bottom handle -> SNAP_CLOSE */
    assert(a7_gesture_feed(&g, true, 320, 165, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, true, 320, 100, &off, &consume) == A7_GESTURE_SHADE_DRAG);
    assert(consume && off == A7_SHADE_FULL_H - 65);
    assert(a7_gesture_feed(&g, false, 320, 100, &off, &consume) == A7_GESTURE_SHADE_CLOSE);
    assert(!g.shade_open && off == 0);

    /* Modal active blocks gesture */
    a7_gesture_set_state(&g, false, true);
    assert(a7_gesture_feed(&g, true, 320, 10, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, true, 320, 100, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, false, 320, 100, &off, &consume) == A7_GESTURE_NONE);
    assert(!consume);

    /* Quick downward flick snaps open even if released above 52px */
    a7_gesture_set_state(&g, false, false);
    assert(a7_gesture_feed(&g, true, 300, 10, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, true, 300, 24, &off, &consume) == A7_GESTURE_SHADE_DRAG);
    assert(a7_gesture_feed(&g, true, 300, 38, &off, &consume) == A7_GESTURE_SHADE_DRAG);
    assert(a7_gesture_feed(&g, false, 300, 38, &off, &consume) == A7_GESTURE_SHADE_OPEN);
    assert(g.shade_open);
}

static void test_scanner_calib_and_thumb(void) {
    const char *cmd =
        "root=/dev/mmcblk0p10 rk_cam_fps=100 rk_led_value=20 "
        "rk_cam_h=360 rk_cam_w=288 rk_cam_win_top=120 rk_cam_win_left=312";
    a7_scanner_calib_t c;
    assert(a7_scanner_parse_cmdline_calib(cmd, &c));
    assert(c.width == 288 && c.height == 360);
    assert(c.win_top == 120 && c.win_left == 312);
    assert(c.fps == 100 && c.led_default == 20);

    uint8_t y8[4 * 4] = {
        0, 0, 255, 255,
        0, 0, 255, 255,
        128, 128, 64, 64,
        128, 128, 64, 64
    };
    uint16_t rgb[2 * 2];
    a7_scanner_y8_to_rgb565_thumb(y8, 4, 4, 4, rgb, 2, 2);
    assert(rgb[0] == 0x0000);
    assert(rgb[1] == 0xFFFF);
    assert(rgb[2] != 0x0000 && rgb[2] != 0xFFFF);
}

static void test_prefs_and_ipc_parser(void) {
    a7_prefs_t p;
    a7_prefs_defaults(&p);
    p.idle_timeout_sec = 180;
    p.anim_enabled = false;
    p.scan_led_default = 75;
    p.last_brightness = 200;

    char buf[256];
    assert(a7_prefs_format(&p, buf, sizeof(buf)) > 0);
    a7_prefs_t p2;
    assert(a7_prefs_parse(buf, &p2));
    assert(p2.idle_timeout_sec == 180);
    assert(p2.anim_enabled == false);
    assert(p2.scan_led_default == 75);
    assert(p2.last_brightness == 200);

    a7_ipc_req_t req;
    assert(a7_ipc_parse_request("{\"cmd\":\"ui.toast\",\"text\":\"Hello \\\"A7\\\"\",\"ms\":1500}", &req));
    assert(strcmp(req.cmd, "ui.toast") == 0);
    assert(strcmp(req.text, "Hello \"A7\"") == 0);
    assert(req.has_ms && req.ms == 1500);

    assert(a7_ipc_parse_request("{\"cmd\":\"ui.shade\",\"open\":true}", &req));
    assert(req.has_open && req.open_flag == true);

    assert(!a7_ipc_parse_request("not json", &req));
    assert(!a7_ipc_parse_request("{}", &req));

    assert(a7_ipc_is_safe_output_path("/tmp/a7_scan.pgm"));
    assert(a7_ipc_is_safe_output_path("/userdisk/a7os/captures/s.pgm"));
    assert(!a7_ipc_is_safe_output_path("/etc/passwd"));
    assert(!a7_ipc_is_safe_output_path("/tmp/../etc/shadow"));

    char esc[64];
    a7_json_escape("a\"b\\c\nd", esc, sizeof(esc));
    assert(strcmp(esc, "a\\\"b\\\\c\\nd") == 0);
}

static void test_files_module(void) {
    char buf[128];
    a7_files_parent_dir("/userdisk/a7os/logs", buf, sizeof(buf));
    assert(strcmp(buf, "/userdisk/a7os") == 0);
    a7_files_parent_dir("/userdisk/", buf, sizeof(buf));
    assert(strcmp(buf, "/") == 0);
    a7_files_parent_dir("/", buf, sizeof(buf));
    assert(strcmp(buf, "/") == 0);

    a7_files_join_path("/", "userdisk", buf, sizeof(buf));
    assert(strcmp(buf, "/userdisk") == 0);
    a7_files_join_path("/userdisk/", "test.pgm", buf, sizeof(buf));
    assert(strcmp(buf, "/userdisk/test.pgm") == 0);

    a7_files_format_size(512, buf, sizeof(buf));
    assert(strcmp(buf, "512B") == 0);
    a7_files_format_size(2048, buf, sizeof(buf));
    assert(strcmp(buf, "2.0K") == 0);
    a7_files_format_size(3u * 1024u * 1024u, buf, sizeof(buf));
    assert(strcmp(buf, "3.0M") == 0);

    assert(a7_files_is_deletable_path("/userdisk/a7os/captures/a.pgm"));
    assert(a7_files_is_deletable_path("/userdata/a7os/prefs.conf"));
    assert(a7_files_is_deletable_path("/tmp/demo.txt"));
    assert(!a7_files_is_deletable_path("/etc/passwd"));
    assert(!a7_files_is_deletable_path("/userdisk/../etc/passwd"));
    assert(!a7_files_is_deletable_path("/userdisk/"));

    assert(a7_files_is_pnm_name("scan_01.PGM"));
    assert(a7_files_is_pnm_name("shot.ppm"));
    assert(!a7_files_is_pnm_name("notes.txt"));
    assert(a7_files_is_text_name("a7-shell.log"));

    /* Synthetic PGM thumbnail load test */
    const char *pgm_path = "/tmp/a7_test_unit.pgm";
    FILE *fp = fopen(pgm_path, "wb");
    assert(fp != NULL);
    fprintf(fp, "P5\n4 4\n255\n");
    uint8_t px[16] = {
        0, 0, 255, 255,
        0, 0, 255, 255,
        255, 255, 0, 0,
        255, 255, 0, 0
    };
    assert(fwrite(px, 1, sizeof(px), fp) == sizeof(px));
    fclose(fp);

    uint16_t thumb[4 * 4];
    int sw = 0, sh = 0;
    assert(a7_files_load_pnm_thumb(pgm_path, thumb, 4, 4, &sw, &sh));
    assert(sw == 4 && sh == 4);
    assert(thumb[0] == 0x0000);
    assert(thumb[3] == 0xFFFF);
    (void)remove(pgm_path);
}

static void test_sdk_ocr_asr_and_manifest_v1(void) {
    /* 1. Extended app.json v1 manifest */
    const char *mjson =
        "{"
        "\"api_version\":1,"
        "\"id\":\"demo-scan-voice\","
        "\"name\":\"扫词语音\","
        "\"version\":\"1.0.0\","
        "\"author\":\"A7-PenOS\","
        "\"description\":\"离线扫词 · 语音识别\","
        "\"exec\":\"/usr/share/a7os/apps/demo-scan-voice/demo-scan-voice\","
        "\"icon\":\"scan\","
        "\"color\":\"#2F7CF6\","
        "\"permissions\":[\"scanner\",\"ocr\",\"audio\",\"asr\",\"net\"]"
        "}";
    a7_app_manifest_t m;
    assert(a7_parse_app_manifest(mjson, &m));
    assert(m.api_version == 1);
    assert(strcmp(m.version, "1.0.0") == 0);
    assert(strcmp(m.author, "A7-PenOS") == 0);
    assert(m.color_hex == 0x2F7CF6u);
    assert(m.permissions == (A7_APP_PERM_SCANNER | A7_APP_PERM_OCR |
                             A7_APP_PERM_AUDIO | A7_APP_PERM_ASR | A7_APP_PERM_NET));

    /* 2. IPC app.launch request */
    a7_ipc_req_t req;
    assert(a7_ipc_parse_request("{\"cmd\":\"app.launch\",\"id\":\"demo-scan-voice\"}", &req));
    assert(strcmp(req.cmd, "app.launch") == 0);
    assert(strcmp(req.id, "demo-scan-voice") == 0);

    /* 3. Audio RMS helper */
    int16_t silence[64];
    memset(silence, 0, sizeof(silence));
    assert(a7_audio_calc_rms_pct(silence, 64) == 0);
    int16_t loud[64];
    for (int i = 0; i < 64; i++) loud[i] = (i & 1) ? 12000 : -12000;
    int pct = a7_audio_calc_rms_pct(loud, 64);
    assert(pct >= 80 && pct <= 100);

    /* 4. OCR config & JSON response parsing */
    a7_ocr_config_t ocfg;
    assert(a7_ocr_config_parse("provider=http_api\nurl=http://192.168.1.5:8000/ocr\nright_hand=0\ntimeout_sec=10\n", &ocfg));
    assert(ocfg.provider == A7_OCR_PROVIDER_HTTP_API);
    assert(!ocfg.right_hand);
    assert(ocfg.timeout_sec == 10);

    char txt[128], err[128];
    assert(a7_ocr_parse_json_response("{\"text\":\"  Hello \\u4e16\\u754c!  \"}", txt, sizeof(txt), err, sizeof(err)));
    assert(strcmp(txt, "Hello 世界!") == 0);
    assert(!a7_ocr_parse_json_response("{\"error\":{\"message\":\"bad image\"}}", txt, sizeof(txt), err, sizeof(err)));
    assert(strcmp(err, "bad image") == 0);

    /* 5. ASR config & JSON response parsing */
    a7_asr_config_t acfg;
    a7_asr_config_defaults(&acfg);
    assert(acfg.provider == A7_ASR_PROVIDER_YOUDAO_WS);
    assert(a7_asr_config_is_ready(&acfg));  /* Native Youdao WS works out-of-the-box without key */
    assert(a7_asr_config_parse("provider=openai_compat\nurl=https://api.siliconflow.cn/v1/audio/transcriptions\napi_key=\n", &acfg));
    assert(!a7_asr_config_is_ready(&acfg)); /* HTTPS cloud with empty key -> not ready */
    assert(a7_asr_config_parse("provider=openai_compat\nurl=http://192.168.1.10:8089/v1/audio/transcriptions\nlanguage=zh\n", &acfg));
    assert(a7_asr_config_is_ready(&acfg));  /* Local HTTP LAN server works without key */

    assert(a7_asr_parse_json_response("{\"text\":\"\\u4f60\\u597dA7\"}", txt, sizeof(txt), err, sizeof(err)));
    assert(strcmp(txt, "你好A7") == 0);
    assert(!a7_asr_parse_json_response("{\"error\":{\"message\":\"invalid_api_key\"}}", txt, sizeof(txt), err, sizeof(err)));
    assert(strcmp(err, "invalid_api_key") == 0);
}

static void test_v15_npu_back_overlay_and_files(void) {
    /* 1. RKNPU /proc/rknpu/load parser */
    int npu = -1;
    assert(a7_parse_rknpu_load("NPU load:  0%\n", &npu) && npu == 0);
    assert(a7_parse_rknpu_load("NPU load: 73%\n", &npu) && npu == 73);
    assert(a7_parse_rknpu_load("NPU load: Core0: 42%, Core1: 88%\n", &npu) && npu == 88);
    assert(!a7_parse_rknpu_load("invalid", &npu));

    /* 2. Overlay prefs persistence roundtrip */
    a7_prefs_t p;
    a7_prefs_defaults(&p);
    assert(!p.perf_overlay_enabled);
    assert(a7_prefs_parse("perf_overlay_enabled=1\nperf_overlay_x=120\nperf_overlay_y=84\n", &p));
    assert(p.perf_overlay_enabled && p.perf_overlay_x == 120 && p.perf_overlay_y == 84);
    char pbuf[256];
    assert(a7_prefs_format(&p, pbuf, sizeof(pbuf)) > 0);
    a7_prefs_t p2;
    assert(a7_prefs_parse(pbuf, &p2));
    assert(p2.perf_overlay_enabled && p2.perf_overlay_x == 120 && p2.perf_overlay_y == 84);

    /* 3. Global edge-back gesture (left & right) + overlay ignore rect */
    a7_gesture_t g;
    a7_gesture_init(&g);
    int32_t off = 0;
    bool consume = false;
    assert(a7_gesture_feed(&g, true, 6, 80, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, true, 30, 82, &off, &consume) == A7_GESTURE_BACK_DRAG);
    assert(consume && off == 24);
    assert(a7_gesture_feed(&g, true, 66, 82, &off, &consume) == A7_GESTURE_BACK_DRAG);
    assert(a7_gesture_feed(&g, false, 66, 82, &off, &consume) == A7_GESTURE_BACK_COMMIT);
    assert(consume);

    /* Right-edge swipe left */
    assert(a7_gesture_feed(&g, true, 634, 90, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, true, 610, 90, &off, &consume) == A7_GESTURE_BACK_DRAG);
    assert(g.back_from_right);
    assert(a7_gesture_feed(&g, true, 570, 90, &off, &consume) == A7_GESTURE_BACK_DRAG);
    assert(a7_gesture_feed(&g, false, 570, 90, &off, &consume) == A7_GESTURE_BACK_COMMIT);

    /* Disabled on Home -> does not arm */
    a7_gesture_set_back_enabled(&g, false);
    assert(a7_gesture_feed(&g, true, 6, 80, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, true, 70, 80, &off, &consume) == A7_GESTURE_NONE);
    assert(!consume);
    assert(a7_gesture_feed(&g, false, 70, 80, &off, &consume) == A7_GESTURE_NONE);

    /* Ignore rect shields floating overlay drags at screen edge */
    a7_gesture_set_back_enabled(&g, true);
    a7_gesture_set_ignore_rect(&g, true, 2, 2, 186, 42);
    assert(a7_gesture_feed(&g, true, 10, 20, &off, &consume) == A7_GESTURE_NONE);
    assert(a7_gesture_feed(&g, true, 90, 20, &off, &consume) == A7_GESTURE_NONE);
    assert(!consume);
    assert(a7_gesture_feed(&g, false, 90, 20, &off, &consume) == A7_GESTURE_NONE);

    /* 4. File Manager CRUD + image/audio classification */
    assert(a7_files_is_valid_name("hello.txt"));
    assert(!a7_files_is_valid_name("../evil"));
    assert(!a7_files_is_valid_name("a/b"));
    assert(a7_files_is_writable_dir("/userdisk"));
    assert(a7_files_is_writable_dir("/tmp"));
    assert(!a7_files_is_writable_dir("/etc"));
    assert(a7_files_is_image_name("photo.PNG"));
    assert(a7_files_is_image_name("pic.jpeg"));
    assert(a7_files_is_image_name("bmp.bmp"));
    assert(a7_files_is_audio_name("voice.WAV"));
    assert(!a7_files_is_audio_name("voice.txt"));

    char fp1[256], fp2[256];
    (void)a7_files_delete("/tmp/a7_ut_note.txt");
    (void)a7_files_delete("/tmp/a7_ut_renamed.txt");
    assert(a7_files_create_file("/tmp", "a7_ut_note.txt", fp1, sizeof(fp1)));
    assert(a7_files_write_text(fp1, "line1\nhello", 11));
    char rbuf[64];
    assert(a7_files_read_text_preview(fp1, rbuf, sizeof(rbuf)) == 11);
    assert(strcmp(rbuf, "line1\nhello") == 0);
    assert(a7_files_rename(fp1, "a7_ut_renamed.txt", fp2, sizeof(fp2)));
    char fp3[256], fp4[256];
    assert(a7_files_copy_file(fp2, "/tmp", fp3, sizeof(fp3)));
    assert(strcmp(fp3, fp2) != 0);
    assert(a7_files_create_dir("/tmp", "a7_ut_dir", fp4, sizeof(fp4)));
    char fp5[256];
    assert(a7_files_move_path(fp3, fp4, fp5, sizeof(fp5)));
    assert(a7_files_delete(fp5));
    assert(a7_files_delete(fp4));
    assert(a7_files_delete(fp2));

    /* /userdata user files deletable, critical stock files protected */
    assert(a7_files_is_deletable_path("/userdata/bili_cv_test.jpg"));
    assert(!a7_files_is_deletable_path("/userdata/.activation"));
    assert(!a7_files_is_deletable_path("/userdata/cfg/foo"));
    char mstr[12];
    a7_files_format_mode(0100755, mstr);
    assert(strcmp(mstr, "-rwxr-xr-x") == 0);
}

/* Minimal host stubs for hal_ocr symbols referenced by scan_session.c */
void a7_ocr_set_options(a7_ocr_t *ocr, bool multi_line, bool math_mode, a7_ocr_format_t fmt) {
    (void)ocr; (void)multi_line; (void)math_mode; (void)fmt;
}
void a7_ocr_set_ten_line(a7_ocr_t *ocr, bool enable) {
    (void)ocr; (void)enable;
}
bool a7_ocr_scan_begin(a7_ocr_t *ocr, uint32_t width, uint32_t height, bool right_hand) {
    (void)ocr; (void)width; (void)height; (void)right_hand; return false;
}
int a7_ocr_scan_push_y8(a7_ocr_t *ocr, const uint8_t *y8, uint32_t stride) {
    (void)ocr; (void)y8; (void)stride; return -1;
}
bool a7_ocr_scan_finish(a7_ocr_t *ocr, a7_ocr_result_t *out) {
    (void)ocr; (void)out; return false;
}
bool a7_ocr_take_last_stitched_y8(a7_ocr_t *ocr, uint8_t **g, uint32_t *w, uint32_t *h) {
    (void)ocr; (void)g; (void)w; (void)h; return false;
}
size_t a7_ocr_get_last_row_boxes(const a7_ocr_t *ocr, a7_ocr_row_box_t *b, size_t m) {
    (void)ocr; (void)b; (void)m; return 0;
}

static uint8_t *make_synthetic_strip(uint32_t w, uint32_t h, uint8_t bg, uint8_t ink, bool draw_box) {
    uint8_t *buf = (uint8_t *)malloc((size_t)w * (size_t)h);
    assert(buf != NULL);
    memset(buf, bg, (size_t)w * (size_t)h);
    if (draw_box) {
        for (uint32_t y = 6; y + 6 < h; y++) {
            for (uint32_t x = 6; x + 6 < w; x++) {
                if (x == 6 || x == w - 7 || y == 6 || y == h - 7 || x == y) {
                    buf[(size_t)y * w + x] = ink;
                }
            }
        }
    } else {
        /* Draw horizontal text-like dashes */
        for (uint32_t y = h / 3; y < (h * 2) / 3; y += 3) {
            for (uint32_t x = 8; x + 8 < w; x++) {
                if (((x / 4) & 1u) == 0) buf[(size_t)y * w + x] = ink;
            }
        }
    }
    return buf;
}

static void test_v2_multiline_math_stitch_and_youdao_asr(void) {
    /* 1. Extended OCR config (multi_line, 10s window, math_mode, format) */
    a7_ocr_config_t ocfg;
    a7_ocr_config_defaults(&ocfg);
    assert(!ocfg.multi_line);
    assert(ocfg.multi_line_window_ms == 10000);
    assert(!ocfg.math_mode);
    assert(ocfg.format == A7_OCR_FORMAT_PLAIN);
    assert(ocfg.save_stitched_img);

    assert(a7_ocr_config_parse(
        "multi_line=1\nmulti_line_window_ms=10000\nmath_mode=1\nformat=latex\n"
        "figure_gap_ms=3200\nsave_dir=/tmp/a7_ut_scans\n", &ocfg));
    assert(ocfg.multi_line);
    assert(ocfg.multi_line_window_ms == 10000);
    assert(ocfg.math_mode);
    assert(ocfg.format == A7_OCR_FORMAT_LATEX);
    assert(ocfg.figure_gap_ms == 3200);

    /* 2. Math detection, normalization & LaTeX/Markdown formatting */
    assert(a7_scan_text_has_math("x^2 + 2x - 3 = 0"));
    assert(a7_scan_text_has_math("已知△ABC中∠C=90°"));
    assert(!a7_scan_text_has_math("Hello world dictionary"));

    char buf[512];
    assert(a7_scan_math_normalize("3 x 4 <= 20，5一2＝3", buf, sizeof(buf)));
    assert(strstr(buf, "3 × 4 ≤ 20") != NULL);
    assert(strstr(buf, "5-2=3") != NULL);

    assert(a7_scan_math_to_latex("已知 x^2 + 1/2 = √(y+1)，求 x 的值", buf, sizeof(buf), true));
    assert(strstr(buf, "已知 ") != NULL);
    assert(strstr(buf, "$x^{2} + \\frac{1}{2} = \\sqrt{y+1}$") != NULL);
    assert(strstr(buf, "求 $x$ 的值") != NULL);

    bool hm = false;
    assert(a7_scan_format_line("x^2 + 1/2 = 3", true, A7_OCR_FORMAT_MARKDOWN, buf, sizeof(buf), &hm));
    assert(hm);
    assert(strncmp(buf, "$$", 2) == 0 && strstr(buf, "\\frac{1}{2}") != NULL);

    /* Math toggle OFF leaves text untouched */
    assert(a7_scan_format_line("1/2 + x^2 = 3", false, A7_OCR_FORMAT_LATEX, buf, sizeof(buf), &hm));
    assert(strcmp(buf, "1/2 + x^2 = 3") == 0);

    /* 3. Pure-C 2D FFT Phase-Correlation strip stitcher:
     *    Test long dynamic canvas growth (>1024px), vertical hand jitter,
     *    and fixed right-edge LED glare hotspot rejection (simulating SC2356 288x120). */
    const uint32_t world_w = 1480, world_h = 120, frame_w = 200;
    uint8_t *world = (uint8_t *)malloc((size_t)world_w * world_h);
    uint8_t *fbuf = (uint8_t *)malloc((size_t)frame_w * world_h);
    assert(world != NULL && fbuf != NULL);
    memset(world, 240, (size_t)world_w * world_h);
    for (uint32_t y = 16; y < world_h - 16; y++) {
        for (uint32_t x = 16; x < world_w - 16; x++) {
            /* Non-periodic synthetic glyph blocks mimicking distinct printed characters */
            uint32_t cell = x / 28u;
            uint32_t lx = x % 28u;
            uint32_t ly = (y - 16u) % 28u;
            uint32_t hash = (cell * 2654435761u) ^ ((y / 28u) * 40503u);
            if (lx >= 3 && lx <= 24 && ly >= 3 && ly <= 24) {
                bool stroke = ((hash & 1u) && lx < 7) ||
                              ((hash & 2u) && ly < 7) ||
                              ((hash & 4u) && lx > 19) ||
                              ((hash & 8u) && ly > 19) ||
                              ((hash & 16u) && (lx + ly >= 23 && lx + ly <= 28)) ||
                              ((hash & 32u) && (lx >= ly && lx - ly <= 5));
                if (stroke) world[(size_t)y * world_w + x] = 28;
            }
        }
    }
    a7_strip_stitcher_t *st = a7_strip_stitcher_create(frame_w, world_h, true);
    assert(st != NULL);
    int step_idx = 0;
    for (uint32_t off = 0; off + frame_w <= world_w; off += 18, step_idx++) {
        int dy = (step_idx % 4 == 1) ? 2 : ((step_idx % 4 == 3) ? -2 : 0);
        for (uint32_t y = 0; y < world_h; y++) {
            int sy = (int)y + dy;
            if (sy < 0) sy = 0;
            if (sy >= (int)world_h) sy = (int)world_h - 1;
            memcpy(fbuf + (size_t)y * frame_w, world + (size_t)sy * world_w + off, frame_w);
            /* Inject bright static LED specular hotspot on right 22% of frame */
            for (uint32_t gx = (frame_w * 78u) / 100u; gx < frame_w; gx++) {
                fbuf[(size_t)y * frame_w + gx] = 255u;
            }
        }
        assert(a7_strip_stitcher_push_y8(st, fbuf, frame_w));
    }
    a7_gray_img_t stitched = {0};
    assert(a7_strip_stitcher_finish(st, &stitched));
    /* Fixed height = 120, dynamically elongated width > 1200 (crossed 1024 realloc!) */
    assert(stitched.h == world_h);
    assert(stitched.w >= 1200 && stitched.w <= 1600);
    a7_gray_img_free(&stitched);
    a7_strip_stitcher_destroy(st);
    free(fbuf);
    free(world);

    /* Dark-background (light text on dark card) bg & ink metrics test */
    uint8_t *dark = make_synthetic_strip(200, 60, 40, 220, true);
    a7_gray_img_t dimg = { dark, 200, 60 };
    a7_strip_ink_metrics_t dm = {0};
    a7_scan_measure_ink_metrics(&dimg, &dm);
    assert(dm.paper_bg < 80 && dm.ink_ratio > 0.015f);
    free(dark);

    /* 4. 10s Multi-line session + right-aligned lower figure composition + PNG & JSON export */
    a7_scan_options_t sopt;
    a7_scan_options_defaults(&sopt);
    sopt.multi_line = true;
    sopt.window_ms = 10000u;
    sopt.math_mode = true;
    sopt.format = A7_OCR_FORMAT_LATEX;
    sopt.save_images = true;
    snprintf(sopt.save_dir, sizeof(sopt.save_dir), "/tmp/a7_ut_study");

    a7_scan_session_t *sess = a7_scan_session_create(NULL, &sopt);
    assert(sess != NULL);

    uint8_t *line1 = make_synthetic_strip(320, 44, 246, 25, false);
    uint8_t *line2 = make_synthetic_strip(260, 44, 246, 25, false);
    uint8_t *fig1  = make_synthetic_strip(140, 96, 246, 20, true);

    assert(a7_scan_session_add_strip(sess, line1, 320, 44, "已知△ABC中∠C=90°", A7_STRIP_KIND_AUTO, 1000));
    assert(a7_scan_session_remaining_ms(sess, 4000) == 7000);
    assert(!a7_scan_session_should_finalize(sess, 9999));

    assert(a7_scan_session_add_strip(sess, line2, 260, 44, "若x^2+2x-3=0，求1/2x", A7_STRIP_KIND_AUTO, 3200));
    /* Auto-classify diagram with empty OCR text & strong geometry ink as FIGURE */
    assert(a7_scan_session_add_strip(sess, fig1, 140, 96, "", A7_STRIP_KIND_AUTO, 7500));
    assert(a7_scan_session_stroke_count(sess) == 3);
    assert(!a7_scan_session_should_finalize(sess, 17499));
    assert(a7_scan_session_should_finalize(sess, 17500)); /* 10s after last stroke (7500 + 10000) */

    a7_study_payload_t pl;
    assert(a7_scan_session_finalize(sess, &pl));
    assert(pl.ok);
    assert(pl.text_line_count == 2);
    assert(pl.figure_count == 1);
    assert(pl.has_math);
    assert(strstr(pl.latex_text, "\\triangle") != NULL);
    assert(strstr(pl.latex_text, "\\frac{1}{2x}") != NULL);

    /* Verify exact geometric invariant:
     * Figure placed BELOW continuous text block and RIGHT-ALIGNED to continuous text block! */
    assert(pl.text_bbox.w > 0 && pl.figure_bbox.w > 0);
    assert(pl.figure_bbox.y > pl.text_bbox.y + pl.text_bbox.h);
    assert(pl.figure_bbox.x + pl.figure_bbox.w == pl.text_bbox.x + pl.text_bbox.w);
    assert(pl.figure_bbox.x > pl.text_bbox.x); /* Narrower figure shifted flush right */

    /* Verify exported PNG signature and JSON study bundle */
    assert(pl.image_png_path[0] != '\0');
    assert(pl.bundle_json_path[0] != '\0');
    FILE *pfp = fopen(pl.image_png_path, "rb");
    assert(pfp != NULL);
    uint8_t sig[8] = {0};
    assert(fread(sig, 1, 8, pfp) == 8);
    fclose(pfp);
    assert(sig[0] == 137 && sig[1] == 'P' && sig[2] == 'N' && sig[3] == 'G');

    FILE *jfp = fopen(pl.bundle_json_path, "rb");
    assert(jfp != NULL);
    char jtxt[2048] = {0};
    size_t jn = fread(jtxt, 1, sizeof(jtxt) - 1, jfp);
    fclose(jfp);
    assert(jn > 100);
    assert(strstr(jtxt, "\"schema_version\": 1") != NULL);
    assert(strstr(jtxt, "\"figure_bbox\"") != NULL);
    assert(strstr(jtxt, "\"kind\": \"figure\"") != NULL);

    (void)remove(pl.image_png_path);
    (void)remove(pl.bundle_json_path);
    a7_study_payload_free(&pl);
    a7_scan_session_destroy(sess);
    free(line1);
    free(line2);
    free(fig1);

    /* 5. Native Youdao WS ASR message parser */
    char atxt[256] = {0}, aerr[128] = {0};
    bool is_fin = false, is_end = false;
    int ecode = -1;
    assert(a7_asr_parse_youdao_ws_msg(
        "{\"action\":\"asrAudioResult\",\"asrAudioResult\":{\"content\":\"你好世界\",\"newSegment\":false}}",
        atxt, sizeof(atxt), &is_fin, &is_end, &ecode, aerr, sizeof(aerr)));
    assert(!is_fin && !is_end && strcmp(atxt, "你好世界") == 0);

    assert(a7_asr_parse_youdao_ws_msg(
        "{\"action\":\"asrAudioAllResult\",\"asrAudioAllResult\":{\"content\":\"你好。测试完成。\"}}",
        atxt, sizeof(atxt), &is_fin, &is_end, &ecode, aerr, sizeof(aerr)));
    assert(is_fin && !is_end && strcmp(atxt, "你好。测试完成。") == 0);

    assert(a7_asr_parse_youdao_ws_msg(
        "{\"action\":\"end\",\"end\":{\"code\":0,\"msg\":\"succ\"}}",
        atxt, sizeof(atxt), &is_fin, &is_end, &ecode, aerr, sizeof(aerr)));
    assert(is_end && ecode == 0);

    /* 6. "一目十行" (Ten-line mode): multi-row segmentation (with realistic illumination
     *    vignetting ramp), partial edge-row filtering, indentation/paragraph layout
     *    preservation, and cross-sweep overlap deduplication */
    const uint32_t tw = 520, th = 260;
    uint8_t *timg = (uint8_t *)malloc((size_t)tw * th);
    assert(timg != NULL);
    /* Realistic illumination vignetting: brighter in middle (210), darker near edges (135) */
    for (uint32_t y = 0; y < th; y++) {
        for (uint32_t x = 0; x < tw; x++) {
            int dx = (int)x - (int)(tw / 2u);
            int dy = (int)y - (int)(th / 2u);
            int drop = (dx * dx) / 1400 + (dy * dy) / 500;
            if (drop > 75) drop = 75;
            timg[(size_t)y * tw + x] = (uint8_t)(210 - drop);
        }
    }
    /* Left solid black bezel (0..39) to test auto bezel skip */
    for (uint32_t y = 0; y < th; y++) memset(timg + (size_t)y * tw, 15, 40);
    /* Row 1: y=[18..62], x=[60..320] (base indent) */
    for (uint32_t y = 18; y <= 62; y++)
        for (uint32_t x = 60; x <= 320; x++)
            if (((x / 5u) & 1u) == 0 && (y % 4u) < 3u) timg[(size_t)y * tw + x] = 30;
    /* Row 2: y=[82..126], x=[130..440] (indented +70px -> ~2 spaces) */
    for (uint32_t y = 82; y <= 126; y++)
        for (uint32_t x = 130; x <= 440; x++)
            if (((x / 5u) & 1u) == 0 && (y % 4u) < 3u) timg[(size_t)y * tw + x] = 30;
    /* Row 3: y=[184..228], x=[60..410] (large gap=58px -> paragraph break) */
    for (uint32_t y = 184; y <= 228; y++)
        for (uint32_t x = 60; x <= 410; x++)
            if (((x / 5u) & 1u) == 0 && (y % 4u) < 3u) timg[(size_t)y * tw + x] = 30;
    /* Partial bottom-edge half-cut row: y=[248..259] (height 12px << 45px -> must be filtered!) */
    for (uint32_t y = 248; y < th; y++)
        for (uint32_t x = 60; x <= 380; x++)
            if (((x / 5u) & 1u) == 0) timg[(size_t)y * tw + x] = 30;

    a7_gray_img_t strip_tl = { timg, tw, th };
    a7_text_row_t rows[A7_TENLINE_MAX_ROWS];
    size_t nr = a7_scan_segment_text_rows(&strip_tl, rows, A7_TENLINE_MAX_ROWS);
    assert(nr == 3);
    assert(rows[0].x0 >= 55 && rows[0].x0 <= 65);
    assert(rows[0].x1 >= 315 && rows[0].x1 <= 330); /* tight crop immune to right vignetting */
    assert(rows[1].indent_px >= 60);
    assert(rows[2].para_break);
    free(timg);

    /* Cross-sweep fuzzy overlap deduplication (sweep1=[1,2,3], sweep2=[2',3,4,5]) */
    a7_doc_line_t doc[16];
    memset(doc, 0, sizeof(doc));
    a7_doc_line_t sw1[3] = {
        { "1.不私自下水游泳；", 0, false },
        { "2.不擅自与他人结伴游", 2, false },
        { "3.不在无家长或教师带领的情况下游泳；", 0, false }
    };
    a7_doc_line_t sw2[4] = {
        { "2.不擅自与他人结伴游泳；", 2, false }, /* fuller version replaces truncated sw1[1] */
        { "3.不在无家长或教师带领的情况下游泳;", 0, false }, /* minor punctuation diff -> deduped */
        { "4.不到无安全设施的水域游泳；", 0, false },
        { "5.不到不熟悉的水域游泳；", 0, true }
    };
    size_t dc = a7_scan_tenline_merge_lines(doc, 0, 16, sw1, 3);
    assert(dc == 3);
    dc = a7_scan_tenline_merge_lines(doc, dc, 16, sw2, 4);
    assert(dc == 5);
    assert(strstr(doc[1].text, "结伴游泳") != NULL); /* upgraded to fuller version */
    assert(doc[1].indent_spaces == 2);
    assert(doc[4].para_break);

    char rendered[1024];
    bool rmath = false;
    a7_scan_tenline_render_doc(doc, dc, false, A7_OCR_FORMAT_PLAIN, rendered, sizeof(rendered), &rmath);
    assert(strstr(rendered, "\n  2.不擅自与他人结伴游泳") != NULL);
    assert(strstr(rendered, "\n\n5.不到不熟悉的水域游泳") != NULL);

    /* 7. LCS fuzzy dedup for fast-sweep dropped-char duplicates WITHOUT merging distinct siblings */
    float sim_dup = a7_scan_line_similarity("4.不到无安全设施、无救援人员的水域游冰；",
                                            "4.不到无安全设施、无援员水游；");
    float sim_sib = a7_scan_line_similarity("4.不到无安全设施、无救援人员的水域游泳；",
                                            "5.不到不熟悉的水域游泳；");
    assert(sim_dup >= 0.80f);
    assert(sim_sib < 0.65f);

    /* 8. Multi-line + Ten-line coexistence: vertical overlap crop-dedup + duplicate sweep filter */
    a7_scan_options_t coopt;
    a7_scan_options_defaults(&coopt);
    coopt.multi_line = true;
    coopt.ten_line_mode = true;
    coopt.save_images = false;
    a7_scan_session_t *cosess = a7_scan_session_create(NULL, &coopt);
    assert(cosess != NULL);

    /* Create two 400x240 strips sharing Row 2 (2 rows each) + a 3rd exact duplicate strip */
    uint8_t *s1 = (uint8_t *)malloc(400u * 240u);
    uint8_t *s2 = (uint8_t *)malloc(400u * 240u);
    assert(s1 && s2);
    memset(s1, 225, 400u * 240u);
    memset(s2, 225, 400u * 240u);
    for (uint32_t y = 0; y < 240; y++) {
        memset(s1 + (size_t)y * 400u, 20, 40); /* Left black bezel */
        memset(s2 + (size_t)y * 400u, 20, 40);
    }
    /* s1 rows: y=[30..85] and y=[115..170]; s2 rows: y=[30..85] (dup) and y=[115..170] (new) */
    for (uint32_t y = 30; y <= 85; y++) {
        for (uint32_t x = 70; x <= 340; x++) {
            if (((x / 5u) & 1u) == 0 && (y % 4u) < 3u) {
                s1[(size_t)y * 400u + x] = 30;
                s2[(size_t)y * 400u + x] = 30;
            }
        }
    }
    for (uint32_t y = 115; y <= 170; y++) {
        for (uint32_t x = 70; x <= 340; x++) {
            if (((x / 5u) & 1u) == 0 && (y % 4u) < 3u) {
                s1[(size_t)y * 400u + x] = 30;
                s2[(size_t)y * 400u + x] = 30;
            }
        }
    }
    assert(a7_scan_session_add_strip(cosess, s1, 400, 240, "1.第一行内容\n2.第二行完整内容", A7_STRIP_KIND_TEXT, 1000));
    assert(a7_scan_session_add_strip(cosess, s2, 400, 240, "2.第二行完整内容\n3.第三行新增内容", A7_STRIP_KIND_TEXT, 2000));
    /* 3rd stroke is a complete duplicate of stroke 2 -> must be filtered out! */
    assert(a7_scan_session_add_strip(cosess, s2, 400, 240, "2.第二行完整内容\n3.第三行新增内容", A7_STRIP_KIND_TEXT, 3000));

    a7_study_payload_t copl;
    assert(a7_scan_session_finalize(cosess, &copl));
    assert(copl.ok);
    assert(copl.text_line_count == 3);
    /* Composed height must be MUCH shorter than naive 3*240=720px because dup row & dup stroke are cropped! */
    assert(copl.stitched_img.h > 180 && copl.stitched_img.h < 320);
    /* Left 40px black bezel must be stripped so width < 400 */
    assert(copl.stitched_img.w < 380);
    a7_study_payload_free(&copl);
    a7_scan_session_destroy(cosess);
    free(s1);
    free(s2);
}

typedef struct {
    int  chunks;
    bool got_done;
    bool cancel_on_second;
    char acc[256];
    char r_acc[256];
    int  tool_events;
    char tool_log[256];
    char title_acc[128];
} ut_sse_ctx_t;

static bool ut_sse_cb(const a7_ai_delta_t *d, void *ud) {
    ut_sse_ctx_t *c = (ut_sse_ctx_t *)ud;
    if (d->done) {
        c->got_done = true;
        return true;
    }
    c->chunks++;
    if (d->tool_event && d->tool_event[0]) {
        c->tool_events++;
        if (c->tool_log[0]) {
            strncat(c->tool_log, "|", sizeof(c->tool_log) - strlen(c->tool_log) - 1u);
        }
        strncat(c->tool_log, d->tool_event, sizeof(c->tool_log) - strlen(c->tool_log) - 1u);
    }
    if (d->title && d->title[0]) {
        strncat(c->title_acc, d->title, sizeof(c->title_acc) - strlen(c->title_acc) - 1u);
    }
    if (d->content && d->content[0]) {
        strncat(c->acc, d->content, sizeof(c->acc) - strlen(c->acc) - 1u);
    }
    if (d->reasoning_content && d->reasoning_content[0]) {
        strncat(c->r_acc, d->reasoning_content, sizeof(c->r_acc) - strlen(c->r_acc) - 1u);
    }
    if (c->cancel_on_second && c->chunks >= 2) return false;
    return true;
}

static void test_v3_openai_api_sdk(void) {
    /* 1. Config defaults, parse, URL normalization, local readiness & key masking */
    a7_ai_config_t cfg;
    a7_ai_config_defaults(&cfg);
    assert(!a7_ai_config_is_ready(&cfg)); /* Cloud endpoint without api_key -> not ready */

    assert(a7_ai_config_parse(
        "base_url=https://api.deepseek.com/v1/\n"
        "api_key=sk-test1234567890abcd\n"
        "model=deepseek-chat\n"
        "vision_model=Qwen/Qwen2.5-VL-7B-Instruct\n"
        "temperature=0.2\nmax_tokens=512\nstream=1\ntimeout_sec=60\n",
        &cfg));
    assert(a7_ai_config_is_ready(&cfg));
    assert(strcmp(cfg.model, "deepseek-chat") == 0);
    assert(strcmp(cfg.vision_model, "Qwen/Qwen2.5-VL-7B-Instruct") == 0);
    assert(cfg.max_tokens == 512 && cfg.stream && cfg.timeout_sec == 60);

    char masked[32] = {0};
    a7_ai_config_mask_key(cfg.api_key, masked, sizeof(masked));
    assert(strcmp(masked, "sk-****abcd") == 0);

    char ep[320] = {0};
    assert(a7_ai_build_endpoint_url("https://api.deepseek.com/v1/", "chat/completions", ep, sizeof(ep)));
    assert(strcmp(ep, "https://api.deepseek.com/v1/chat/completions") == 0);
    /* Already-full URL should not double-append endpoint */
    assert(a7_ai_build_endpoint_url("https://api.deepseek.com/v1/chat/completions", "chat/completions", ep, sizeof(ep)));
    assert(strcmp(ep, "https://api.deepseek.com/v1/chat/completions") == 0);

    /* Local LAN Ollama server does not require api_key */
    a7_ai_config_t loc;
    assert(a7_ai_config_parse("base_url=http://192.168.1.5:11434/v1\nmodel=qwen2.5:7b\n", &loc));
    assert(a7_ai_config_is_ready(&loc));

    /* 2. RFC 4648 Base64 encoding */
    size_t blen = 0;
    char *b1 = a7_ai_base64_encode((const uint8_t *)"Man", 3, &blen);
    assert(b1 && blen == 4 && strcmp(b1, "TWFu") == 0);
    free(b1);
    char *b2 = a7_ai_base64_encode((const uint8_t *)"Ma", 2, &blen);
    assert(b2 && blen == 4 && strcmp(b2, "TWE=") == 0);
    free(b2);
    char *b3 = a7_ai_base64_encode((const uint8_t *)"M", 1, &blen);
    assert(b3 && blen == 4 && strcmp(b3, "TQ==") == 0);
    free(b3);

    /* 3. Chat Completions JSON request builder (multimodal vision + JSON mode + escaping) */
    a7_ai_message_t msgs[2];
    memset(msgs, 0, sizeof(msgs));
    msgs[0].role = A7_AI_ROLE_SYSTEM;
    msgs[0].content = "你是\"解题助手\"\n输出JSON";
    msgs[1].role = A7_AI_ROLE_USER;
    msgs[1].content = "求 x^2=4";
    msgs[1].image_url = "data:image/png;base64,iVBORw0=";
    msgs[1].image_detail = "high";

    a7_ai_request_t req;
    a7_ai_request_init(&req);
    req.messages = msgs;
    req.message_count = 2;
    req.response_format = A7_AI_RESP_JSON_OBJECT;

    char *jreq = a7_ai_build_chat_json(&cfg, &req);
    assert(jreq != NULL);
    /* Auto-selected vision_model because image_url is present */
    assert(strstr(jreq, "\"model\":\"Qwen/Qwen2.5-VL-7B-Instruct\"") != NULL);
    assert(strstr(jreq, "\\\"解题助手\\\"\\n输出JSON") != NULL);
    assert(strstr(jreq, "\"type\":\"image_url\"") != NULL);
    assert(strstr(jreq, "\"detail\":\"high\"") != NULL);
    assert(strstr(jreq, "\"stream\":true") != NULL);
    assert(strstr(jreq, "\"include_usage\":true") != NULL);
    assert(strstr(jreq, "\"response_format\":{\"type\":\"json_object\"}") != NULL);
    free(jreq);

    /* 4. Non-streaming JSON response parser (\uXXXX + surrogate pair emoji + reasoning + usage) */
    const char *sync_resp =
        "{\"id\":\"chatcmpl-1\",\"model\":\"deepseek-reasoner\","
        "\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\","
        "\"reasoning_content\":\"\\u601d\\u8003\\u4e2d\",\"content\":\"\\u4f60\\u597d\\uD83D\\uDE80\\n$x=\\\\pm 2$\"},"
        "\"finish_reason\":\"stop\"}],"
        "\"usage\":{\"prompt_tokens\":18,\"completion_tokens\":24,\"total_tokens\":42}}";
    a7_ai_result_t res;
    memset(&res, 0, sizeof(res));
    assert(a7_ai_parse_chat_json(sync_resp, &res));
    assert(res.ok && strcmp(res.model_used, "deepseek-reasoner") == 0);
    assert(strcmp(res.finish_reason, "stop") == 0);
    assert(res.prompt_tokens == 18 && res.completion_tokens == 24 && res.total_tokens == 42);
    assert(res.reasoning_content && strcmp(res.reasoning_content, "思考中") == 0);
    assert(res.content && strstr(res.content, "你好\xF0\x9F\x9A\x80\n$x=\\pm 2$") != NULL);
    a7_ai_result_free(&res);

    /* Error JSON extraction */
    char errmsg[128] = {0};
    assert(a7_ai_parse_error_json(
        "{\"error\":{\"message\":\"Incorrect API key\",\"type\":\"invalid_request_error\",\"code\":\"invalid_api_key\"}}",
        errmsg, sizeof(errmsg)));
    assert(strstr(errmsg, "invalid_api_key") != NULL && strstr(errmsg, "Incorrect API key") != NULL);

    /* 5. Incremental SSE parser with fragmented chunks + reasoning + usage + [DONE] */
    const char *sse_stream =
        "data: {\"model\":\"deepseek-r1\",\"choices\":[{\"delta\":{\"reasoning_content\":\"先算\"}}]}\r\n\r\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"答案是\"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\" 42\"},\"finish_reason\":\"stop\"}],"
        "\"usage\":{\"prompt_tokens\":10,\"completion_tokens\":5,\"total_tokens\":15}}\n\n"
        "data: [DONE]\n\n";
    ut_sse_ctx_t sctx;
    memset(&sctx, 0, sizeof(sctx));
    a7_ai_sse_t *sse = a7_ai_sse_create(ut_sse_cb, &sctx);
    assert(sse != NULL);
    /* Feed in tiny 11-byte fragments to stress line/UTF-8 boundary splitting */
    size_t slen = strlen(sse_stream);
    for (size_t off = 0; off < slen; off += 11u) {
        size_t take = (off + 11u <= slen) ? 11u : (slen - off);
        assert(a7_ai_sse_feed(sse, sse_stream + off, take));
    }
    memset(&res, 0, sizeof(res));
    assert(a7_ai_sse_finish(sse, &res));
    assert(sctx.got_done && strcmp(sctx.r_acc, "先算") == 0 && strcmp(sctx.acc, "答案是 42") == 0);
    assert(res.content && strcmp(res.content, "答案是 42") == 0);
    assert(res.reasoning_content && strcmp(res.reasoning_content, "先算") == 0);
    assert(res.total_tokens == 15 && strcmp(res.finish_reason, "stop") == 0);
    a7_ai_result_free(&res);
    a7_ai_sse_destroy(sse);

    /* SSE mid-stream cancellation when callback returns false */
    memset(&sctx, 0, sizeof(sctx));
    sctx.cancel_on_second = true;
    sse = a7_ai_sse_create(ut_sse_cb, &sctx);
    assert(!a7_ai_sse_feed(sse, sse_stream, slen));
    memset(&res, 0, sizeof(res));
    assert(!a7_ai_sse_finish(sse, &res));
    assert(res.cancelled);
    a7_ai_result_free(&res);
    a7_ai_sse_destroy(sse);

    /* 6. /v1/models JSON parser */
    a7_ai_model_list_t ml;
    memset(&ml, 0, sizeof(ml));
    assert(a7_ai_parse_models_json(
        "{\"object\":\"list\",\"data\":[{\"id\":\"gpt-4o-mini\",\"object\":\"model\"},"
        "{\"id\":\"deepseek-chat\",\"object\":\"model\"}]}", &ml));
    assert(ml.ok && ml.count == 2);
    assert(strcmp(ml.ids[0], "gpt-4o-mini") == 0 && strcmp(ml.ids[1], "deepseek-chat") == 0);
}

static void test_v4_os_v2_calc_notes_dict_and_png(void) {
    /* 1. Scientific Calculator Engine (calc_eval) */
    double val = 0.0;
    char fmt[64] = {0}, err[128] = {0};
    assert(a7_calc_eval("2 + 3 * 4", true, &val, fmt, sizeof(fmt), err, sizeof(err)) && fabs(val - 14.0) < 1e-9);
    assert(a7_calc_eval("2^3^2", true, &val, fmt, sizeof(fmt), err, sizeof(err)) && fabs(val - 512.0) < 1e-9);
    assert(a7_calc_eval("-2^2 + 3(4+1)", true, &val, fmt, sizeof(fmt), err, sizeof(err)) && fabs(val - 11.0) < 1e-9);
    assert(a7_calc_eval("2sin(30) + cos(60)", true, &val, fmt, sizeof(fmt), err, sizeof(err)) && fabs(val - 1.5) < 1e-9);
    assert(a7_calc_eval("sin(pi/2) + ln(e^2) + log(1000)", false, &val, fmt, sizeof(fmt), err, sizeof(err)) && fabs(val - 6.0) < 1e-9);
    assert(a7_calc_eval_with_ans("2ans + sqrt(16)", true, 5.5, &val, fmt, sizeof(fmt), err, sizeof(err)) && fabs(val - 15.0) < 1e-9);
    assert(!a7_calc_eval("10 / (3 - 3)", true, &val, fmt, sizeof(fmt), err, sizeof(err)) && err[0] != '\0');

    char norm_expr[128] = {0};
    assert(a7_calc_normalize_ocr("计算：3×(4+5)² ÷ 9 =", norm_expr, sizeof(norm_expr)));
    assert(a7_calc_eval(norm_expr, true, &val, fmt, sizeof(fmt), err, sizeof(err)) && fabs(val - 27.0) < 1e-9);

    /* 2. Notes & Mistake Book Engine (notes_store) */
    const char *ndir = "/tmp/a7_ut_notes";
    int rc_rm = system("rm -rf /tmp/a7_ut_notes");
    (void)rc_rm;
    a7_note_t n1, n2;
    memset(&n1, 0, sizeof(n1));
    snprintf(n1.tag, sizeof(n1.tag), "错题");
    snprintf(n1.front, sizeof(n1.front), "已知 x^2 - 5x + 6 = 0，求 x");
    snprintf(n1.back, sizeof(n1.back), "因式分解得 (x-2)(x-3)=0，故 x=2 或 3");
    n1.created_ms = 1700000001000ULL;
    assert(a7_notes_save(ndir, &n1) && n1.id[0] != '\0' && n1.title[0] != '\0');

    memset(&n2, 0, sizeof(n2));
    snprintf(n2.tag, sizeof(n2.tag), "生词");
    snprintf(n2.front, sizeof(n2.front), "velocity");
    snprintf(n2.back, sizeof(n2.back), "n. 速度（矢量）");
    n2.created_ms = 1700000002000ULL;
    assert(a7_notes_save(ndir, &n2));

    a7_note_t loaded;
    assert(a7_notes_load(ndir, n1.id, &loaded));
    assert(strcmp(loaded.tag, "错题") == 0 && strstr(loaded.back, "x=2") != NULL);
    assert(!a7_notes_load(ndir, "../etc/passwd", &loaded)); /* path traversal blocked */

    a7_note_t list[8];
    assert(a7_notes_list(ndir, "全部", list, 8) == 2);
    assert(strcmp(list[0].id, n2.id) == 0); /* newest first */
    assert(a7_notes_list(ndir, "生词", list, 8) == 1);
    assert(a7_notes_set_mastered(ndir, n1.id, true));
    assert(a7_notes_list(ndir, "未掌握", list, 8) == 1 && strcmp(list[0].id, n2.id) == 0);
    assert(a7_notes_delete(ndir, n1.id));
    assert(a7_notes_delete(ndir, n2.id));
    rc_rm = system("rm -rf /tmp/a7_ut_notes");
    (void)rc_rm;

    /* 3. Offline English-Chinese Dictionary Engine (dict_local) */
    size_t dcnt = a7_dict_builtin_count();
    assert(dcnt >= 500);
    /* Mathematically prove built-in dictionary is strictly sorted for O(log N) bsearch */
    a7_dict_entry_t prev_e, cur_e;
    assert(a7_dict_builtin_get(0, &prev_e));
    for (size_t i = 1; i < dcnt; i++) {
        assert(a7_dict_builtin_get(i, &cur_e));
        assert(strcmp(prev_e.word, cur_e.word) < 0);
        prev_e = cur_e;
    }

    char clean_w[64] = {0}, stem[64] = {0};
    assert(a7_dict_is_single_english_word("  \"Velocity,\" ", clean_w, sizeof(clean_w)));
    assert(strcmp(clean_w, "velocity") == 0);
    assert(!a7_dict_is_single_english_word("two words", clean_w, sizeof(clean_w)));

    assert(a7_dict_lookup("Velocity!", &cur_e, stem, sizeof(stem)));
    assert(strcmp(cur_e.word, "velocity") == 0 && stem[0] == '\0');
    assert(a7_dict_lookup("went", &cur_e, stem, sizeof(stem)) && strcmp(cur_e.word, "go") == 0);
    assert(a7_dict_lookup("children", &cur_e, stem, sizeof(stem)) && strcmp(cur_e.word, "child") == 0);
    assert(a7_dict_lookup("running", &cur_e, stem, sizeof(stem)) && strcmp(cur_e.word, "run") == 0);
    assert(a7_dict_lookup("making", &cur_e, stem, sizeof(stem)) && strcmp(cur_e.word, "make") == 0);
    assert(a7_dict_lookup("stopped", &cur_e, stem, sizeof(stem)) && strcmp(cur_e.word, "stop") == 0);
    assert(a7_dict_lookup("equations", &cur_e, stem, sizeof(stem)) && strcmp(cur_e.word, "equation") == 0);

    a7_dict_entry_t pref[8];
    size_t pn = a7_dict_search_prefix("calc", pref, 8);
    assert(pn >= 1 && strcmp(pref[0].word, "calculate") == 0);

    /* Custom TSV user dictionary override test */
    FILE *cfp = fopen("/tmp/a7_ut_dict.tsv", "w");
    assert(cfp != NULL);
    fprintf(cfp, "# comment line\nrv1106\t/ɑːr viː/\tn.\t瑞芯微低功耗AI芯片\tRV1106 powers A7-PenOS.\n");
    fclose(cfp);
    assert(a7_dict_load_custom("/tmp/a7_ut_dict.tsv") && a7_dict_custom_count() == 1);
    assert(a7_dict_lookup("RV1106", &cur_e, NULL, 0) && cur_e.from_custom);
    a7_dict_unload_custom();
    (void)remove("/tmp/a7_ut_dict.tsv");

    /* 4. Zlib-compressed PNG export verification */
    uint8_t *strip = make_synthetic_strip(640, 120, 245, 22, false);
    const char *zpng = "/tmp/a7_ut_zpng.png";
    assert(a7_scan_save_png_y8(zpng, strip, 640, 120));
    struct stat st;
    assert(stat(zpng, &st) == 0);
    /* Raw uncompressed would be > 76,800 bytes; zlib Sub-filter should crush it to < 10 KB */
    assert(st.st_size > 100 && st.st_size < 12000);
    (void)remove(zpng);
    free(strip);
}

static void test_v5_srs_sm2_and_v21_prefs(void) {
    /* 1. SM-2 spaced repetition engine */
    a7_srs_deck_t *deck = (a7_srs_deck_t *)calloc(1, sizeof(*deck));
    assert(deck != NULL);
    a7_srs_deck_init(deck);

    uint64_t day0 = 20450;
    size_t seeded = a7_srs_seed_from_dict(deck, 15, day0);
    assert(seeded == 15 && deck->count == 15);

    a7_srs_card_t *c = a7_srs_find_or_add(deck, "Algorithm", day0);
    assert(c != NULL && strcmp(c->word, "algorithm") == 0);
    a7_srs_review(deck, c, A7_SRS_GOOD, day0);
    assert(c->reps == 1 && c->interval_days == 1 && c->due_day == day0 + 1);
    a7_srs_review(deck, c, A7_SRS_GOOD, day0 + 1);
    assert(c->reps == 2 && c->interval_days == 6 && c->due_day == day0 + 7);
    a7_srs_review(deck, c, A7_SRS_EASY, day0 + 7);
    assert(c->reps == 3 && c->interval_days >= 14);
    assert(deck->streak_days >= 1 && deck->total_reviews == 3);

    size_t tot = 0, due = 0, mast = 0;
    a7_srs_stats(deck, day0 + 7, &tot, &due, &mast);
    assert(tot == deck->count && mast >= 1);

    const char *srs_path = "/tmp/a7_ut_srs.json";
    assert(a7_srs_save(srs_path, deck));
    a7_srs_deck_t *deck2 = (a7_srs_deck_t *)calloc(1, sizeof(*deck2));
    assert(deck2 != NULL);
    assert(a7_srs_load(srs_path, deck2));
    assert(deck2->count == deck->count && deck2->total_reviews == 3);
    (void)remove(srs_path);
    free(deck2);
    free(deck);

    /* 2. v2.1 prefs lockscreen & power_profile round-trip */
    a7_prefs_t p;
    a7_prefs_defaults(&p);
    assert(!p.lockscreen_enabled && p.power_profile == 0);
    p.lockscreen_enabled = true;
    p.power_profile = 1;
    char pbuf[512] = {0};
    assert(a7_prefs_format(&p, pbuf, sizeof(pbuf)) > 0);
    a7_prefs_t p2;
    assert(a7_prefs_parse(pbuf, &p2));
    assert(p2.lockscreen_enabled && p2.power_profile == 1);
}

static void test_v6_security_and_edge_cases(void) {
    /* 1. Math LaTeX recursion depth cap (no stack overflow on deeply nested input) */
    char deep[256];
    memset(deep, '(', 40);
    memcpy(deep + 40, "x+1", 3);
    memset(deep + 43, ')', 40);
    deep[83] = '/';
    deep[84] = '2';
    deep[85] = '\0';
    char lout[1024] = {0};
    assert(a7_scan_math_to_latex(deep, lout, sizeof(lout), true));
    assert(lout[0] == '$');

    char deep_rad[256] = {0};
    size_t rp = 0;
    for (int i = 0; i < 32 && rp + 6 < sizeof(deep_rad); i++) {
        memcpy(deep_rad + rp, "\xE2\x88\x9A(", 4); /* √( */
        rp += 4;
    }
    deep_rad[rp++] = '9';
    for (int i = 0; i < 32 && rp + 1 < sizeof(deep_rad); i++) deep_rad[rp++] = ')';
    deep_rad[rp] = '\0';
    assert(a7_scan_math_to_latex(deep_rad, lout, sizeof(lout), false));
    assert(strlen(lout) > 0);

    /* 2. WAV chunk 32-bit overflow & truncation safety in a7_audio_probe_wav */
    const char *bad_wav = "/tmp/a7_ut_bad.wav";
    FILE *wf = fopen(bad_wav, "wb");
    assert(wf != NULL);
    const uint8_t bad_hdr[44] = {
        'R','I','F','F', 0xFF,0xFF,0xFF,0xFF, 'W','A','V','E',
        'f','m','t',' ', 16,0,0,0, 1,0, 1,0, 0x80,0x3E,0,0, 0x00,0x7D,0,0, 2,0, 16,0,
        'd','a','t','a', 0xFF,0xFF,0xFF,0xFF
    };
    assert(fwrite(bad_hdr, 1, sizeof(bad_hdr), wf) == sizeof(bad_hdr));
    int16_t samples[160] = {0}; /* 10ms @ 16kHz = 320 bytes */
    assert(fwrite(samples, 1, sizeof(samples), wf) == sizeof(samples));
    fclose(wf);
    a7_wav_info_t wi;
    assert(a7_audio_probe_wav(bad_wav, &wi));
    assert(wi.data_bytes == sizeof(samples));
    assert(wi.duration_ms == 10u);
    (void)remove(bad_wav);

    /* Huge unknown chunk skip must fail safely instead of looping or seeking past EOF */
    wf = fopen(bad_wav, "wb");
    assert(wf != NULL);
    const uint8_t huge_skip[28] = {
        'R','I','F','F', 20,0,0,0, 'W','A','V','E',
        'J','U','N','K', 0xFE,0xFF,0xFF,0xFF, 0,0,0,0, 0,0,0,0
    };
    assert(fwrite(huge_skip, 1, sizeof(huge_skip), wf) == sizeof(huge_skip));
    fclose(wf);
    assert(!a7_audio_probe_wav(bad_wav, &wi));
    (void)remove(bad_wav);

    /* 3. Scientific calculator edge cases */
    double cv = 0.0;
    char cfmt[64] = {0}, cerr[128] = {0};
    assert(!a7_calc_eval_with_ans("1/0", true, 0.0, &cv, cfmt, sizeof(cfmt), cerr, sizeof(cerr)));
    assert(!a7_calc_eval_with_ans("sqrt(-4)", true, 0.0, &cv, cfmt, sizeof(cfmt), cerr, sizeof(cerr)));
    assert(!a7_calc_eval_with_ans("ln(0)", true, 0.0, &cv, cfmt, sizeof(cfmt), cerr, sizeof(cerr)));
    assert(!a7_calc_eval_with_ans("log(-10)", true, 0.0, &cv, cfmt, sizeof(cfmt), cerr, sizeof(cerr)));
    assert(!a7_calc_eval_with_ans("1e308*10", true, 0.0, &cv, cfmt, sizeof(cfmt), cerr, sizeof(cerr)));
    assert(!a7_calc_eval_with_ans("2+", true, 0.0, &cv, cfmt, sizeof(cfmt), cerr, sizeof(cerr)));
    assert(a7_calc_eval_with_ans("ans*3+1", true, 4.0, &cv, cfmt, sizeof(cfmt), cerr, sizeof(cerr)) && fabs(cv - 13.0) < 1e-9);
    assert(a7_calc_eval_with_ans("((((2+3))))", true, 0.0, &cv, cfmt, sizeof(cfmt), cerr, sizeof(cerr)) && fabs(cv - 5.0) < 1e-9);

    /* 4. SRS corrupted/empty JSON resilience & AGAIN reset */
    const char *bad_srs = "/tmp/a7_ut_bad_srs.json";
    FILE *sf = fopen(bad_srs, "wb");
    assert(sf != NULL);
    fputs("{corrupted json", sf);
    fclose(sf);
    a7_srs_deck_t *d = (a7_srs_deck_t *)calloc(1, sizeof(*d));
    assert(d != NULL);
    a7_srs_deck_init(d);
    (void)a7_srs_load(bad_srs, d); /* must not crash or overflow */
    (void)remove(bad_srs);
    a7_srs_card_t *card = a7_srs_find_or_add(d, "Resilient", 100);
    assert(card != NULL);
    a7_srs_review(d, card, A7_SRS_GOOD, 100);
    a7_srs_review(d, card, A7_SRS_GOOD, 101);
    assert(card->reps == 2);
    a7_srs_review(d, card, A7_SRS_AGAIN, 102);
    assert(card->reps == 0 && card->interval_days == 1 && card->lapses == 1 && card->due_day == 103);
    free(d);

    /* 5. Dictionary edge cases & irregular stemming */
    a7_dict_entry_t de;
    char stem[64];
    assert(!a7_dict_lookup("", &de, NULL, 0));
    assert(!a7_dict_lookup(NULL, &de, NULL, 0));
    assert(!a7_dict_lookup("!!!???", &de, NULL, 0));
    assert(a7_dict_lookup("  \"CHILDREN!\" ", &de, stem, sizeof(stem)));
    assert(strcmp(de.word, "child") == 0);
    assert(a7_dict_lookup("BOUGHT", &de, stem, sizeof(stem)));
    assert(strcmp(de.word, "buy") == 0);
    assert(a7_dict_search_prefix("ab", &de, 0) == 0);

    /* 6. File security guards: path traversal, protected userdata, control chars */
    assert(!a7_files_is_deletable_path("/userdata/.activation"));
    assert(!a7_files_is_deletable_path("/userdata/axs_tp_fw_check_info"));
    assert(!a7_files_is_deletable_path("/userdisk/../etc/passwd"));
    assert(!a7_files_is_deletable_path("/etc/shadow"));
    assert(!a7_files_is_valid_name("foo/bar"));
    assert(!a7_files_is_valid_name(".."));
    assert(!a7_files_is_valid_name("bad\nname.txt"));
    assert(!a7_files_is_valid_name(""));
    assert(a7_files_is_valid_name("notes_v2.md"));

    const char *src_tmp = "/tmp/a7_ut_cp_src.txt";
    char cp1[384] = {0}, cp2[384] = {0};
    assert(a7_files_write_text(src_tmp, "hello", 5));
    assert(a7_files_copy_file(src_tmp, "/tmp", cp1, sizeof(cp1)));
    assert(a7_files_copy_file(src_tmp, "/tmp", cp2, sizeof(cp2)));
    assert(strcmp(cp1, src_tmp) != 0 && strcmp(cp2, cp1) != 0);
    (void)a7_files_delete(cp1);
    (void)a7_files_delete(cp2);
    (void)a7_files_delete(src_tmp);
}

static void test_v7_ipc_storage_and_parsers(void) {
    /* 1. IPC JSON parser hardening: \uXXXX, surrogates, trailing garbage, nested skip, ERANGE */
    a7_ipc_req_t req;
    assert(a7_ipc_parse_request("{\"cmd\":\"ui.toast\",\"text\":\"\\u4e2d\\u6587\\uD83D\\uDE00\"}", &req));
    assert(strcmp(req.cmd, "ui.toast") == 0);
    assert(strcmp(req.text, "\xE4\xB8\xAD\xE6\x96\x87\xF0\x9F\x98\x80") == 0);

    assert(!a7_ipc_parse_request("{\"cmd\":\"ping\"}junk", &req));
    assert(!a7_ipc_parse_request("{\"cmd\":\"ui.shade\",\"open\":trueish}", &req));
    assert(!a7_ipc_parse_request("{\"cmd\":\"ping\",\"x\":nullify}", &req));
    assert(a7_ipc_parse_request("{\"cmd\":\"ping\",\"meta\":{\"a\":[1,true,false,null],\"b\":\"ok\"}} \n", &req));
    assert(strcmp(req.cmd, "ping") == 0);

    assert(a7_ipc_parse_request("{\"cmd\":\"led.set\",\"val\":999999999999999999999}", &req));
    assert(req.has_val && req.val == 2147483647);
    assert(a7_ipc_parse_request("{\"cmd\":\"led.set\",\"val\":-999999999999999999999}", &req));
    assert(req.has_val && req.val == (-2147483647 - 1));

    assert(!a7_ipc_parse_request(
        "{\"cmd\":\"ping\",\"x\":[[[[[[[[[[[[[[1]]]]]]]]]]]]]]}", &req));

    /* 2. AI config validation rejects NaN/out-of-range temperature & max_tokens */
    a7_ai_config_t acfg;
    assert(a7_ai_config_parse(
        "temperature = nan\nmax_tokens = 0\n", &acfg));
    assert(acfg.temperature > 0.29f && acfg.temperature < 0.31f);
    assert(acfg.max_tokens == 1024);
    assert(a7_ai_config_parse(
        "temperature = 99\nmax_tokens = 999999\n", &acfg));
    assert(acfg.temperature > 0.29f && acfg.temperature < 0.31f);
    assert(acfg.max_tokens == 1024);
    assert(a7_ai_config_parse(
        "temperature = 0.7\nmax_tokens = 2048\n", &acfg));
    assert(acfg.temperature > 0.69f && acfg.temperature < 0.71f);
    assert(acfg.max_tokens == 2048);

    /* 3. SSE parser fed byte-by-byte with CRLF, comments, reasoning, UTF-8 & usage */
    const char *sse_stream =
        ": keepalive\r\n"
        "data: {\"model\":\"qwen-test\",\"choices\":[{\"delta\":{\"reasoning_content\":\"\xE6\x80\x9D\xE8\x80\x83\"}}]}\r\n"
        "\r\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"\xE4\xBD\xA0\xE5\xA5\xBD\"}}]}\r\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"!\"},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":3,\"completion_tokens\":2,\"total_tokens\":5}}\r\n"
        "data: [DONE]\r\n";
    a7_ai_sse_t *sse = a7_ai_sse_create(NULL, NULL);
    assert(sse != NULL);
    size_t slen = strlen(sse_stream);
    for (size_t i = 0; i < slen; i++) {
        assert(a7_ai_sse_feed(sse, sse_stream + i, 1));
    }
    a7_ai_result_t ares;
    memset(&ares, 0, sizeof(ares));
    assert(a7_ai_sse_finish(sse, &ares));
    assert(ares.content && strcmp(ares.content, "\xE4\xBD\xA0\xE5\xA5\xBD!") == 0);
    assert(ares.reasoning_content && strcmp(ares.reasoning_content, "\xE6\x80\x9D\xE8\x80\x83") == 0);
    assert(strcmp(ares.model_used, "qwen-test") == 0);
    assert(ares.total_tokens == 5);
    a7_ai_result_free(&ares);
    a7_ai_sse_destroy(sse);

    /* Non-SSE JSON error fallback */
    const char *err_body = "{\"error\":{\"code\":\"rate_limit\",\"message\":\"slow down\"}}";
    sse = a7_ai_sse_create(NULL, NULL);
    assert(sse != NULL);
    assert(a7_ai_sse_feed(sse, err_body, strlen(err_body)));
    memset(&ares, 0, sizeof(ares));
    assert(!a7_ai_sse_finish(sse, &ares));
    assert(strstr(ares.error, "rate_limit") != NULL);
    a7_ai_result_free(&ares);
    a7_ai_sse_destroy(sse);

    /* 4. OCR/ASR escaped key inside string literal must not spoof extracted fields */
    char parsed_txt[128] = {0}, parsed_err[128] = {0};
    assert(a7_ocr_parse_json_response(
        "{\"debug\":\"see \\\"text\\\": \\\"WRONG\\\"\",\"text\":\"RIGHT\"}",
        parsed_txt, sizeof(parsed_txt), parsed_err, sizeof(parsed_err)));
    assert(strcmp(parsed_txt, "RIGHT") == 0);

    bool is_final = false, is_end = false;
    int end_code = -1;
    assert(a7_asr_parse_youdao_ws_msg(
        "{\"action\":\"end\",\"msg\":\"bad \\\"code\\\": 999\",\"code\":0}",
        parsed_txt, sizeof(parsed_txt), &is_final, &is_end, &end_code,
        parsed_err, sizeof(parsed_err)));
    assert(is_end && end_code == 0);

    /* 5. Notes JSON hardening: saturation, bool delimiter, invalid IDs, round-trip */
    const char *ndir = "/tmp/a7_ut_notes_v7";
    a7_note_t *n = (a7_note_t *)calloc(1, sizeof(*n));
    assert(n != NULL);
    snprintf(n->id, sizeof(n->id), "../evil");
    assert(!a7_notes_save(ndir, n));
    snprintf(n->id, sizeof(n->id), "a/b");
    assert(!a7_notes_save(ndir, n));
    snprintf(n->id, sizeof(n->id), ".hidden");
    assert(!a7_notes_save(ndir, n));
    snprintf(n->id, sizeof(n->id), "bad..id");
    assert(!a7_notes_save(ndir, n));

    const char *edge_note_path = "/tmp/a7_ut_notes_v7/edge_v7.json";
    memset(n, 0, sizeof(*n));
    snprintf(n->id, sizeof(n->id), "edge_v7");
    snprintf(n->front, sizeof(n->front), "Q: \"hello\\nworld\"");
    assert(a7_notes_save(ndir, n));

    FILE *nf = fopen(edge_note_path, "wb");
    assert(nf != NULL);
    fputs("{\"id\":\"edge_v7\",\"tag\":\"\xE9\x94\x99\xE9\xA2\x98\",\"front\":\"ok\","
          "\"created_ms\":99999999999999999999999999,\"mastered\":trueish}", nf);
    fclose(nf);
    assert(a7_notes_load(ndir, "edge_v7", n));
    assert(n->created_ms == UINT64_MAX);
    assert(!n->mastered); /* "trueish" must not parse as true */
    assert(a7_notes_set_mastered(ndir, "edge_v7", true));
    assert(a7_notes_load(ndir, "edge_v7", n) && n->mastered);
    assert(a7_notes_list(ndir, "\xE9\x94\x99\xE9\xA2\x98", n, 1) == 1);
    assert(a7_notes_delete(ndir, "edge_v7"));
    (void)rmdir(ndir);
    free(n);

    /* 6. SRS delimiter rejection & clean round-trip */
    const char *srs_tmp = "/tmp/a7_ut_srs_v7.json";
    FILE *sf = fopen(srs_tmp, "wb");
    assert(sf != NULL);
    fputs("{\"cards\":[{\"word\":\"alpha\",\"ease\":2.5,\"extra\":trueish}]}", sf);
    fclose(sf);
    a7_srs_deck_t *d = (a7_srs_deck_t *)calloc(1, sizeof(*d));
    assert(d != NULL);
    assert(!a7_srs_load(srs_tmp, d));
    (void)remove(srs_tmp);
    a7_srs_card_t *c = a7_srs_find_or_add(d, "beta", 50);
    assert(c != NULL);
    a7_srs_review(d, c, A7_SRS_EASY, 50);
    assert(a7_srs_save(srs_tmp, d));
    assert(a7_srs_load(srs_tmp, d) && d->count == 1 && strcmp(d->cards[0].word, "beta") == 0);
    (void)remove(srs_tmp);
    free(d);

    /* 7. PNG/PGM 32-bit overflow guard & atomic PNG signature/IHDR verification */
    uint8_t tiny_px[4] = { 10, 80, 160, 240 };
    assert(!a7_scan_save_png_y8("/tmp/a7_ut_ovf.png", tiny_px, 65535u, 65537u));
    assert(!a7_scan_save_pgm_y8("/tmp/a7_ut_ovf.pgm", tiny_px, 65535u, 65537u));
    const char *ok_png = "/tmp/a7_ut_ok_v7.png";
    assert(a7_scan_save_png_y8(ok_png, tiny_px, 2u, 2u));
    FILE *pf = fopen(ok_png, "rb");
    assert(pf != NULL);
    uint8_t phdr[24] = {0};
    assert(fread(phdr, 1, sizeof(phdr), pf) == sizeof(phdr));
    fclose(pf);
    const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    assert(memcmp(phdr, sig, 8) == 0 && memcmp(phdr + 12, "IHDR", 4) == 0);
    assert(phdr[19] == 2u && phdr[23] == 2u);
    (void)remove(ok_png);

    /* 8. Ten-line overlap deduplication keeps fuller overlapping line */
    a7_doc_line_t doc_lines[8];
    a7_doc_line_t inc_lines[4];
    memset(doc_lines, 0, sizeof(doc_lines));
    memset(inc_lines, 0, sizeof(inc_lines));
    snprintf(doc_lines[0].text, sizeof(doc_lines[0].text), "First line of text");
    snprintf(doc_lines[1].text, sizeof(doc_lines[1].text), "Second line ok");
    snprintf(inc_lines[0].text, sizeof(inc_lines[0].text), "Second line okay!");
    snprintf(inc_lines[1].text, sizeof(inc_lines[1].text), "Third line appended");
    size_t merged = a7_scan_tenline_merge_lines(doc_lines, 2, 8, inc_lines, 2);
    assert(merged == 3);
    assert(strcmp(doc_lines[1].text, "Second line okay!") == 0);
    assert(strcmp(doc_lines[2].text, "Third line appended") == 0);
}

static void test_v8_hardening_and_lifecycle(void) {
    /* 1. Segment-based dotdot check allows legitimate ".." in filename while blocking traversal */
    assert(a7_files_is_deletable_path("/userdisk/notes..v2.txt"));
    assert(a7_files_is_writable_dir("/userdisk/dir..v2"));
    assert(!a7_files_is_deletable_path("/userdisk/../etc/passwd"));
    assert(!a7_files_is_deletable_path("/userdisk/sub/.."));
    assert(!a7_files_is_writable_dir("/userdisk/.."));

    /* 2. Hostile BMP header with INT32_MIN height must be rejected without UB */
    const char *bad_bmp = "/tmp/a7_ut_bad_h.bmp";
    uint8_t bmp_hdr[54];
    memset(bmp_hdr, 0, sizeof(bmp_hdr));
    bmp_hdr[0] = 'B';
    bmp_hdr[1] = 'M';
    bmp_hdr[10] = 54; /* data_off */
    bmp_hdr[18] = 4;  /* width = 4 */
    bmp_hdr[25] = 0x80; /* height = INT32_MIN (-2147483648) LE */
    bmp_hdr[28] = 24; /* bpp = 24 */
    FILE *bf = fopen(bad_bmp, "wb");
    assert(bf != NULL);
    assert(fwrite(bmp_hdr, 1, sizeof(bmp_hdr), bf) == sizeof(bmp_hdr));
    fclose(bf);
    uint16_t thumb[16];
    assert(!a7_files_load_image_thumb(bad_bmp, thumb, 4, 4, NULL, NULL));
    (void)remove(bad_bmp);

    /* 3. App manifest rejects bogus bool literal, lone surrogate, and api_version overflow */
    a7_app_manifest_t m;
    assert(!a7_parse_app_manifest(
        "{\"id\":\"t1\",\"name\":\"T\",\"exec\":\"/usr/bin/t\",\"extra\":trueish}", &m));
    assert(!a7_parse_app_manifest(
        "{\"id\":\"t1\",\"name\":\"\\uD800\",\"exec\":\"/usr/bin/t\"}", &m));
    assert(!a7_parse_app_manifest(
        "{\"id\":\"t1\",\"name\":\"\\uDC00\",\"exec\":\"/usr/bin/t\"}", &m));
    assert(!a7_parse_app_manifest(
        "{\"id\":\"t1\",\"name\":\"T\",\"exec\":\"/usr/bin/t\",\"api_version\":99999999999999999999}", &m));
    assert(a7_parse_app_manifest(
        "{\"id\":\"t1\",\"name\":\"T\",\"exec\":\"/usr/bin/t\",\"extra\":true,\"api_version\":1}", &m));

    /* 4. Custom TSV dictionary loader (2/3/5 columns), lookup priority, prefix dedup & unload */
    const char *tsv = "/tmp/a7_ut_dict_v8.tsv";
    FILE *df = fopen(tsv, "wb");
    assert(df != NULL);
    fputs("# comment line\n"
          "apple\t[custom]\tn.\t自定义苹果释义\tI eat an apple.\n"
          "zzqword\t测试新词\n"
          "zzqverb\tv.\t测试动词\n"
          "badline_no_tab\n", df);
    fclose(df);
    assert(a7_dict_load_custom(tsv));
    assert(a7_dict_custom_count() == 3);
    a7_dict_entry_t de;
    assert(a7_dict_lookup("apple", &de, NULL, 0) && de.from_custom);
    assert(a7_dict_lookup("zzqword", &de, NULL, 0) && strcmp(de.meaning, "测试新词") == 0);
    assert(a7_dict_lookup("zzqverb", &de, NULL, 0) && strcmp(de.pos, "v.") == 0);
    a7_dict_entry_t prefs[8];
    size_t pn = a7_dict_search_prefix("apple", prefs, 8);
    assert(pn >= 1 && prefs[0].from_custom);
    for (size_t i = 1; i < pn; i++) {
        assert(strcmp(prefs[i].word, "apple") != 0); /* Deduplicated against custom */
    }
    a7_dict_unload_custom();
    assert(a7_dict_custom_count() == 0);
    (void)remove(tsv);

    /* 5. Scan session add_strip / undo / finalize / atomic export round-trip */
    const char *sdir = "/tmp/a7_ut_scan_v8";
    a7_scan_options_t opt;
    a7_scan_options_defaults(&opt);
    opt.multi_line = true;
    opt.save_images = true;
    opt.figure_gap_ms = 999999u; /* Must clamp to <= 15000ms */
    snprintf(opt.save_dir, sizeof(opt.save_dir), "%s", sdir);
    a7_scan_session_t *sess = a7_scan_session_create(NULL, &opt);
    assert(sess != NULL);
    a7_scan_options_t got_opt;
    a7_scan_session_get_options(sess, &got_opt);
    assert(got_opt.figure_gap_ms == 15000u);

    uint8_t strip[32 * 8];
    memset(strip, 240, sizeof(strip));
    for (int x = 4; x < 28; x++) strip[4 * 32 + x] = 20;
    assert(a7_scan_session_add_strip(sess, strip, 32, 8, "Hello v8", A7_STRIP_KIND_TEXT, 1000));
    assert(a7_scan_session_add_strip(sess, strip, 32, 8, "Mistake line", A7_STRIP_KIND_TEXT, 1500));
    assert(a7_scan_session_stroke_count(sess) == 2);
    assert(a7_scan_session_undo_last(sess));
    assert(a7_scan_session_stroke_count(sess) == 1);

    a7_study_payload_t *pl = (a7_study_payload_t *)calloc(1, sizeof(*pl));
    assert(pl != NULL);
    assert(a7_scan_session_finalize(sess, pl));
    assert(pl->ok && pl->image_png_path[0] != '\0' && pl->bundle_json_path[0] != '\0');
    assert(access(pl->image_png_path, R_OK) == 0);
    assert(access(pl->bundle_json_path, R_OK) == 0);
    (void)remove(pl->image_png_path);
    (void)remove(pl->bundle_json_path);
    (void)rmdir(sdir);
    a7_study_payload_free(pl);
    free(pl);
    a7_scan_session_destroy(sess);

    /* 6. Calc OCR normalization & Wi-Fi SSID truncated hex escape edges */
    char norm[128] = {0};
    assert(!a7_calc_normalize_ocr("", norm, sizeof(norm)));
    assert(a7_calc_normalize_ocr("2 × 3 + 4 = ", norm, sizeof(norm)));
    assert(strcmp(norm, "2 * 3 + 4") == 0);

    char ssid[64] = {0};
    a7_wifi_unescape_ssid("Test\\x4", ssid, sizeof(ssid));
    assert(strcmp(ssid, "Test\\x4") == 0);
    a7_wifi_unescape_ssid("Hi\\x41!", ssid, sizeof(ssid));
    assert(strcmp(ssid, "HiA!") == 0);
}

static void test_v9_edge_cases_and_roundtrips(void) {
    /* 1. AI config parsing edge cases & key masking */
    a7_ai_config_t acfg;
    assert(a7_ai_config_parse("# comment\nbase_url=http://192.168.1.5:11434/v1\nmodel=qwen2.5:7b\nstream=0\ntemperature=-1\ntimeout_sec=-5\ninsecure_tls=1\n", &acfg));
    assert(a7_ai_config_is_ready(&acfg)); /* LAN URL valid without api_key */
    assert(!acfg.stream && acfg.insecure_tls);
    assert(acfg.timeout_sec >= 5);

    char masked[64] = {0};
    a7_ai_config_mask_key("sk-1234567890abcdef", masked, sizeof(masked));
    assert(strstr(masked, "1234567890") == NULL && masked[0] != '\0');
    a7_ai_config_mask_key("short", masked, sizeof(masked));
    assert(strcmp(masked, "****") == 0 || strstr(masked, "hort") == NULL);

    /* 2. OCR config parsing edge cases & format clamping */
    a7_ocr_config_t ocfg;
    assert(a7_ocr_config_parse("ten_line=1\nmulti_line=1\nmulti_line_window_ms=100\nformat=markdown\nmath_mode=1\n", &ocfg));
    assert(ocfg.ten_line_mode && ocfg.multi_line && ocfg.math_mode);
    assert(ocfg.format == A7_OCR_FORMAT_MARKDOWN);
    assert(ocfg.multi_line_window_ms >= 2000);
    assert(!a7_ocr_config_parse("format=bogus_fmt\n", &ocfg));
    assert(ocfg.format == A7_OCR_FORMAT_PLAIN);

    /* 3. Calc eval edge cases: errors, nested parens, right-assoc power, ans, implicit mul */
    double val = 0.0;
    char fmt[64] = {0}, err[128] = {0};
    assert(!a7_calc_eval("1/0", true, &val, fmt, sizeof(fmt), err, sizeof(err)) && err[0] != '\0');
    assert(!a7_calc_eval("sqrt(-9)", true, &val, fmt, sizeof(fmt), err, sizeof(err)));
    assert(!a7_calc_eval("log(0)", true, &val, fmt, sizeof(fmt), err, sizeof(err)));
    assert(!a7_calc_eval("((1+2)", true, &val, fmt, sizeof(fmt), err, sizeof(err)));
    assert(!a7_calc_eval("2 + * 3", true, &val, fmt, sizeof(fmt), err, sizeof(err)));
    assert(a7_calc_eval("2^3^2", true, &val, fmt, sizeof(fmt), err, sizeof(err)));
    assert(fabs(val - 512.0) < 1e-9);
    assert(a7_calc_eval("(((1+2)*(3+4))+2(5))", true, &val, fmt, sizeof(fmt), err, sizeof(err)));
    assert(fabs(val - 31.0) < 1e-9);
    assert(a7_calc_eval_with_ans("ans*2+1", true, 12.5, &val, fmt, sizeof(fmt), err, sizeof(err)));
    assert(fabs(val - 26.0) < 1e-9 && strcmp(fmt, "26") == 0);

    /* 4. Study bundle -> Notes & Mistake Book full round-trip + mastery + filter + delete */
    const char *sdir = "/tmp/a7_ut_scan_v9";
    const char *ndir = "/tmp/a7_ut_notes_v9";
    a7_scan_options_t opt;
    a7_scan_options_defaults(&opt);
    opt.multi_line = true;
    opt.save_images = true;
    snprintf(opt.save_dir, sizeof(opt.save_dir), "%s", sdir);
    a7_scan_session_t *sess = a7_scan_session_create(NULL, &opt);
    assert(sess != NULL);
    uint8_t strip[32 * 8];
    memset(strip, 240, sizeof(strip));
    for (int x = 2; x < 30; x++) strip[3 * 32 + x] = 18;
    assert(a7_scan_session_add_strip(sess, strip, 32, 8, "Solve x^2 - 4 = 0", A7_STRIP_KIND_TEXT, 1000));
    a7_study_payload_t *pl = (a7_study_payload_t *)calloc(1, sizeof(*pl));
    a7_note_t *imported = (a7_note_t *)calloc(1, sizeof(*imported));
    a7_note_t *listed = (a7_note_t *)calloc(4, sizeof(*listed));
    assert(pl && imported && listed);
    assert(a7_scan_session_finalize(sess, pl));
    assert(a7_notes_import_study_bundle(ndir, pl->bundle_json_path, "错题", "x = ±2", imported));
    assert(imported->id[0] != '\0' && strcmp(imported->tag, "错题") == 0 && !imported->mastered);
    assert(strstr(imported->front, "x^2 - 4") != NULL && strstr(imported->back, "x = ±2") != NULL);
    assert(a7_notes_list(ndir, "未掌握", listed, 4) == 1);
    assert(a7_notes_set_mastered(ndir, imported->id, true));
    assert(a7_notes_list(ndir, "未掌握", listed, 4) == 0);
    assert(a7_notes_list(ndir, "错题", listed, 4) == 1 && listed[0].mastered);
    assert(a7_notes_delete(ndir, imported->id));
    assert(a7_notes_list(ndir, "全部", listed, 4) == 0);
    (void)remove(pl->image_png_path);
    (void)remove(pl->bundle_json_path);
    (void)rmdir(sdir);
    (void)rmdir(ndir);
    a7_study_payload_free(pl);
    free(pl);
    free(imported);
    free(listed);
    a7_scan_session_destroy(sess);

    /* 5. SM-2 AGAIN reset, streak break & NULL-deck interval preview */
    a7_srs_deck_t *deck = (a7_srs_deck_t *)calloc(1, sizeof(*deck));
    assert(deck != NULL);
    a7_srs_deck_init(deck);
    uint64_t d0 = 20500;
    a7_srs_card_t *card = a7_srs_find_or_add(deck, "Entropy", d0);
    assert(card != NULL);
    a7_srs_review(deck, card, A7_SRS_GOOD, d0);
    assert(deck->streak_days == 1 && card->reps == 1);
    a7_srs_review(deck, card, A7_SRS_GOOD, d0 + 1);
    assert(deck->streak_days == 2 && card->reps == 2 && card->interval_days == 6);
    a7_srs_review(deck, card, A7_SRS_AGAIN, d0 + 7); /* Gap resets streak to 1; AGAIN resets reps & increments lapses */
    assert(card->reps == 0 && card->interval_days == 1 && card->lapses == 1 && deck->streak_days == 1);
    a7_srs_card_t preview = *card;
    a7_srs_review(NULL, &preview, A7_SRS_EASY, d0 + 7);
    assert(preview.reps == 1 && deck->total_reviews == 3);
    free(deck);

    /* 6. Dictionary custom override & unload cleanly restores built-in */
    const char *tsv = "/tmp/a7_ut_dict_v9.tsv";
    FILE *fp = fopen(tsv, "w");
    assert(fp != NULL);
    fprintf(fp, "algorithm\t/ˈælɡərɪðəm/\tn.\t自定义算法释义\tCustom example.\n");
    fclose(fp);
    a7_dict_entry_t de;
    assert(a7_dict_load_custom(tsv) && a7_dict_lookup("ALGORITHM", &de, NULL, 0));
    assert(de.from_custom && strcmp(de.meaning, "自定义算法释义") == 0);
    a7_dict_unload_custom();
    assert(a7_dict_custom_count() == 0);
    assert(a7_dict_lookup("algorithm", &de, NULL, 0) && !de.from_custom);
    (void)remove(tsv);
}

static void test_v10_rfc1918_srs_clamp_and_prefs_edges(void) {
    /* 1. Strict RFC 1918 172.16.0.0/12 check in a7_ai_config_is_ready() */
    a7_ai_config_t cfg;
    a7_ai_config_defaults(&cfg);
    cfg.api_key[0] = '\0';
    snprintf(cfg.base_url, sizeof(cfg.base_url), "http://172.16.0.1:11434/v1");
    assert(a7_ai_config_is_ready(&cfg));
    snprintf(cfg.base_url, sizeof(cfg.base_url), "http://172.31.255.10:11434/v1");
    assert(a7_ai_config_is_ready(&cfg));
    snprintf(cfg.base_url, sizeof(cfg.base_url), "http://172.15.1.1:11434/v1");
    assert(!a7_ai_config_is_ready(&cfg));
    snprintf(cfg.base_url, sizeof(cfg.base_url), "http://172.32.1.1:11434/v1");
    assert(!a7_ai_config_is_ready(&cfg));
    snprintf(cfg.base_url, sizeof(cfg.base_url), "http://172.100.2.3/v1");
    assert(!a7_ai_config_is_ready(&cfg));

    /* 2. AI JSON parser surrogate pair vs lone surrogate handling */
    a7_ai_result_t ar;
    memset(&ar, 0, sizeof(ar));
    assert(a7_ai_parse_chat_json("{\"choices\":[{\"message\":{\"content\":\"A\\uD800B\\uD83D\\uDE00C\"}}]}", &ar));
    assert(ar.content && strcmp(ar.content, "AB\xF0\x9F\x98\x80" "C") == 0);
    a7_ai_result_free(&ar);

    /* 3. SRS JSON loader clamps corrupted interval_days and uint32 counters */
    const char *srs_bad = "/tmp/a7_ut_srs_v10.json";
    FILE *fp = fopen(srs_bad, "wb");
    assert(fp != NULL);
    fprintf(fp,
            "{\"total_reviews\":999999999999,\"today_reviews\":999999999999,\"streak_days\":999999999999,"
            "\"cards\":[{\"word\":\"clamp\",\"ease\":2.5,\"interval_days\":999999999,\"reps\":5,\"due_day\":10}]}\n");
    fclose(fp);
    a7_srs_deck_t *deck = (a7_srs_deck_t *)calloc(1, sizeof(*deck));
    assert(deck != NULL);
    assert(a7_srs_load(srs_bad, deck));
    assert(deck->total_reviews == UINT32_MAX && deck->today_reviews == UINT32_MAX && deck->streak_days == UINT32_MAX);
    assert(deck->count == 1 && deck->cards[0].interval_days == 3650);
    a7_srs_review(deck, &deck->cards[0], A7_SRS_EASY, 20);
    assert(deck->cards[0].interval_days == 3650);
    free(deck);
    (void)remove(srs_bad);

    /* 4. SRS rejects lone UTF-16 surrogate in JSON word */
    fp = fopen(srs_bad, "wb");
    assert(fp != NULL);
    fprintf(fp, "{\"cards\":[{\"word\":\"bad\\uD800\"}]}\n");
    fclose(fp);
    deck = (a7_srs_deck_t *)calloc(1, sizeof(*deck));
    assert(deck != NULL);
    assert(!a7_srs_load(srs_bad, deck));
    free(deck);
    (void)remove(srs_bad);

    /* 5. Prefs NULL guard & clamping */
    assert(!a7_prefs_load(false, NULL));
    a7_prefs_t pf;
    assert(a7_prefs_parse("scan_led_default=999\nlast_brightness=1\npower_profile=9\nperf_overlay_x=-5\nperf_overlay_y=999\n", &pf));
    assert(pf.scan_led_default == 255 && pf.last_brightness == 10 && pf.power_profile == 2);
    assert(pf.perf_overlay_x == 0 && pf.perf_overlay_y == 171);
}

static bool cand_list_contains(const a7_pinyin_cand_t *cands, size_t n,
                               const char *text, uint8_t expected_consumed,
                               bool check_consumed) {
    for (size_t i = 0; i < n; i++) {
        if (strcmp(cands[i].text, text) == 0) {
            if (!check_consumed || cands[i].consumed == expected_consumed) {
                return true;
            }
        }
    }
    return false;
}

static bool dict_list_contains_word(const a7_dict_entry_t *entries, size_t n, const char *word) {
    for (size_t i = 0; i < n; i++) {
        if (strcmp(entries[i].word, word) == 0) {
            return true;
        }
    }
    return false;
}

static void test_v7_pinyin_clipboard_notify_and_cn_dict(void) {
    /* 1. Pinyin syllable validator */
    assert(a7_pinyin_is_syllable("a"));
    assert(!a7_pinyin_is_syllable("zh")); /* initial only, not a full syllable */
    assert(!a7_pinyin_is_syllable("ch"));
    assert(!a7_pinyin_is_syllable("sh"));
    assert(a7_pinyin_is_syllable("zhuang"));
    assert(a7_pinyin_is_syllable("ZHUANG"));
    assert(a7_pinyin_is_syllable("lv"));
    assert(a7_pinyin_is_syllable("nv"));
    assert(a7_pinyin_is_syllable("zuo"));
    assert(!a7_pinyin_is_syllable(""));
    assert(!a7_pinyin_is_syllable(NULL));
    assert(!a7_pinyin_is_syllable("123"));
    assert(!a7_pinyin_is_syllable("zzz"));

    /* 2. Pinyin query ranking & edge cases */
    a7_pinyin_cand_t cands[24];
    size_t n = a7_pinyin_query("nihao", cands, 24);
    assert(n >= 2u);
    assert(strcmp(cands[0].text, "你好") == 0);
    assert(cands[0].consumed == 5u);
    assert(cands[0].is_phrase);
    assert(cand_list_contains(cands, n, "你", 2u, true));

    n = a7_pinyin_query("nh", cands, 24);
    assert(n > 0u);
    assert(cand_list_contains(cands, n, "你好", 2u, true));

    n = a7_pinyin_query("xuexi", cands, 24);
    assert(n > 0u);
    assert(strcmp(cands[0].text, "学习") == 0);
    assert(cands[0].consumed == 5u);

    n = a7_pinyin_query("ct", cands, 24);
    assert(n > 0u);
    assert(cand_list_contains(cands, n, "错题", 2u, true));

    n = a7_pinyin_query("zh", cands, 24);
    assert(n > 0u);

    assert(a7_pinyin_query("", cands, 24) == 0u);
    assert(a7_pinyin_query(NULL, cands, 24) == 0u);
    assert(a7_pinyin_query("123", cands, 24) == 0u);
    assert(a7_pinyin_query("ZZZ", cands, 24) == 0u);
    assert(a7_pinyin_query("nihao", cands, 0u) == 0u);
    assert(a7_pinyin_query("nihao", NULL, 8u) == 0u);

    /* 3. Pinyin associative prediction */
    n = a7_pinyin_associate("学", cands, 24);
    assert(n > 0u);
    assert(cand_list_contains(cands, n, "习", 0u, false));

    n = a7_pinyin_associate("错题", cands, 24);
    assert(n > 0u);
    assert(cand_list_contains(cands, n, "本", 0u, false));

    assert(a7_pinyin_associate(NULL, cands, 24) == 0u);
    assert(a7_pinyin_associate("", cands, 24) == 0u);
    assert(a7_pinyin_associate("学", cands, 0u) == 0u);

    /* 4. System Clipboard atomic persistence, 0600 mode, dedup & cap */
    const char *clip_path = "/tmp/a7_ut_clip.json";
    (void)remove(clip_path);

    const char *sample_clip = "Hello \"A7-PenOS\"\n中文剪贴板\\path\tend";
    assert(a7_clip_set_at(clip_path, sample_clip, "unit-test"));

    struct stat st_clip;
    assert(stat(clip_path, &st_clip) == 0);
    assert((st_clip.st_mode & 0777) == 0600);

    char got_clip[A7_CLIP_MAX_TEXT] = {0};
    assert(a7_clip_get_at(clip_path, got_clip, sizeof(got_clip)));
    assert(strcmp(got_clip, sample_clip) == 0);

    assert(a7_clip_set_at(clip_path, "item_alpha", "app1"));
    assert(a7_clip_set_at(clip_path, "item_beta", "app2"));
    assert(a7_clip_set_at(clip_path, "item_alpha", "app3")); /* dedup promotes to index 0 */

    a7_clip_item_t *clip_hist = (a7_clip_item_t *)calloc(16u, sizeof(*clip_hist));
    assert(clip_hist != NULL);
    size_t ch_n = a7_clip_history_at(clip_path, clip_hist, 16u);
    assert(ch_n == 3u);
    assert(strcmp(clip_hist[0].text, "item_alpha") == 0);
    assert(strcmp(clip_hist[0].source, "app3") == 0);
    assert(strcmp(clip_hist[1].text, "item_beta") == 0);
    assert(strcmp(clip_hist[2].text, sample_clip) == 0);

    /* Exceed A7_CLIP_MAX_ITEMS (12) -> caps at 12, newest at index 0 */
    for (int i = 0; i < 15; i++) {
        char buf[64];
        snprintf(buf, sizeof(buf), "clip_entry_%02d", i);
        assert(a7_clip_set_at(clip_path, buf, "loop"));
    }
    ch_n = a7_clip_history_at(clip_path, clip_hist, 16u);
    assert(ch_n == A7_CLIP_MAX_ITEMS);
    assert(strcmp(clip_hist[0].text, "clip_entry_14") == 0);

    assert(a7_clip_clear_at(clip_path));
    assert(a7_clip_history_at(clip_path, clip_hist, 16u) == 0u);
    assert(!a7_clip_get_at(clip_path, got_clip, sizeof(got_clip)));
    free(clip_hist);
    (void)remove(clip_path);

    /* 5. Notification bus: push INFO/WARN/ERR, unread, ordering, mark read, cap, corrupt JSON */
    const char *notify_path = "/tmp/a7_ut_notify.json";
    (void)remove(notify_path);

    uint32_t id1 = a7_notify_push_at(notify_path, A7_NOTIFY_INFO, "sync", "同步完成", "时钟已校准");
    uint32_t id2 = a7_notify_push_at(notify_path, A7_NOTIFY_WARN, "system", "电量偏低", "电量低于 10%");
    uint32_t id3 = a7_notify_push_at(notify_path, A7_NOTIFY_ERR,  "ai",     "请求失败", "网络连接超时");
    assert(id1 > 0u && id2 > id1 && id3 > id2);

    struct stat st_notify;
    assert(stat(notify_path, &st_notify) == 0);
    assert((st_notify.st_mode & 0777) == 0600);

    assert(a7_notify_unread_count_at(notify_path) == 3u);

    a7_notify_item_t *nitems = (a7_notify_item_t *)calloc(20u, sizeof(*nitems));
    assert(nitems != NULL);
    size_t nn = a7_notify_list_at(notify_path, nitems, 20u);
    assert(nn == 3u);
    /* Newest-first ordering */
    assert(nitems[0].id == id3 && nitems[0].level == A7_NOTIFY_ERR && !nitems[0].read);
    assert(strcmp(nitems[0].app, "ai") == 0 && strcmp(nitems[0].title, "请求失败") == 0);
    assert(nitems[1].id == id2 && nitems[1].level == A7_NOTIFY_WARN && !nitems[1].read);
    assert(nitems[2].id == id1 && nitems[2].level == A7_NOTIFY_INFO && !nitems[2].read);

    assert(a7_notify_mark_all_read_at(notify_path));
    assert(a7_notify_unread_count_at(notify_path) == 0u);
    nn = a7_notify_list_at(notify_path, nitems, 20u);
    assert(nn == 3u && nitems[0].read && nitems[1].read && nitems[2].read);

    /* Push >16 items -> caps at A7_NOTIFY_MAX_ITEMS (16) */
    for (int i = 0; i < 18; i++) {
        char ttl[48];
        snprintf(ttl, sizeof(ttl), "Note %02d", i);
        assert(a7_notify_push_at(notify_path, A7_NOTIFY_INFO, "test", ttl, "body") > 0u);
    }
    nn = a7_notify_list_at(notify_path, nitems, 20u);
    assert(nn == A7_NOTIFY_MAX_ITEMS);
    assert(strcmp(nitems[0].title, "Note 17") == 0);

    /* Corrupted JSON resilience */
    FILE *nf = fopen(notify_path, "wb");
    assert(nf != NULL);
    fputs("{\"next_id\": [corrupted!!", nf);
    fclose(nf);
    assert(a7_notify_list_at(notify_path, nitems, 20u) == 0u);
    assert(a7_notify_unread_count_at(notify_path) == 0u);
    assert(a7_notify_push_at(notify_path, A7_NOTIFY_INFO, "sys", "恢复", "正常写入") > 0u);
    assert(a7_notify_unread_count_at(notify_path) == 1u);

    assert(a7_notify_clear_at(notify_path));
    assert(a7_notify_list_at(notify_path, nitems, 20u) == 0u);
    assert(a7_notify_unread_count_at(notify_path) == 0u);
    free(nitems);
    (void)remove(notify_path);

    /* 6. Reverse Chinese-to-English dictionary search */
    a7_dict_entry_t *cn_res = (a7_dict_entry_t *)calloc(16u, sizeof(*cn_res));
    assert(cn_res != NULL);
    size_t cn_n = a7_dict_search_cn("能力", cn_res, 16u);
    assert(cn_n > 0u);
    assert(strcmp(cn_res[0].word, "ability") == 0);

    cn_n = a7_dict_search_cn("学习", cn_res, 16u);
    assert(cn_n > 0u);
    assert(dict_list_contains_word(cn_res, cn_n, "study") ||
           dict_list_contains_word(cn_res, cn_n, "learn"));

    cn_n = a7_dict_search_cn("   能力   ", cn_res, 16u);
    assert(cn_n > 0u);
    assert(strcmp(cn_res[0].word, "ability") == 0);

    assert(a7_dict_search_cn("", cn_res, 16u) == 0u);
    assert(a7_dict_search_cn(NULL, cn_res, 16u) == 0u);
    assert(a7_dict_search_cn("能力", cn_res, 0u) == 0u);
    free(cn_res);

    /* 7. IPC parser for v2.2 clipboard & notification payloads */
    a7_ipc_req_t req;
    assert(a7_ipc_parse_request(
        "{\"cmd\":\"clip.set\",\"text\":\"Hello \\\"剪贴板\\\"\\nLine2\",\"source\":\"reader\"}",
        &req));
    assert(strcmp(req.cmd, "clip.set") == 0);
    assert(strcmp(req.text, "Hello \"剪贴板\"\nLine2") == 0);
    assert(strcmp(req.source, "reader") == 0);

    assert(a7_ipc_parse_request("{\"cmd\":\"clip.get\"}", &req));
    assert(strcmp(req.cmd, "clip.get") == 0);
    assert(a7_ipc_parse_request("{\"cmd\":\"clip.clear\"}", &req));
    assert(strcmp(req.cmd, "clip.clear") == 0);

    assert(a7_ipc_parse_request(
        "{\"cmd\":\"notify.push\",\"title\":\"电量偏低\",\"body\":\"电量低于 10%\",\"app\":\"system\",\"level\":1}",
        &req));
    assert(strcmp(req.cmd, "notify.push") == 0);
    assert(strcmp(req.title, "电量偏低") == 0);
    assert(strcmp(req.body, "电量低于 10%") == 0);
    assert(strcmp(req.source, "system") == 0);
    assert(req.has_level && req.level == 1);

    assert(a7_ipc_parse_request(
        "{\"cmd\":\"notify.push\",\"title\":\"错误\",\"body\":\"超时\",\"source\":\"net\",\"level\":\"err\"}",
        &req));
    assert(strcmp(req.source, "net") == 0);
    assert(req.has_level && req.level == 2);

    assert(a7_ipc_parse_request("{\"cmd\":\"notify.list\"}", &req));
    assert(strcmp(req.cmd, "notify.list") == 0);
    assert(a7_ipc_parse_request("{\"cmd\":\"notify.clear\"}", &req));
    assert(strcmp(req.cmd, "notify.clear") == 0);
}

static void test_v11_ai_client_core(void) {
    /* 1. reasoning_effort config parsing (case-insensitive & aliases) + JSON serialization */
    a7_ai_config_t cfg;
    assert(a7_ai_config_parse(
        "base_url=https://api.openai.com/v1\n"
        "api_key=sk-testkey12345678\n"
        "model=o3-mini\n"
        "reasoning_effort=HIGH\n", &cfg));
    assert(strcmp(cfg.reasoning_effort, "high") == 0);

    a7_ai_message_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.role = A7_AI_ROLE_USER;
    msg.content = "1+1=?";
    a7_ai_request_t req;
    a7_ai_request_init(&req);
    req.messages = &msg;
    req.message_count = 1;

    /* Inherit cfg.reasoning_effort ("high") */
    char *j1 = a7_ai_build_chat_json(&cfg, &req);
    assert(j1 && strstr(j1, "\"reasoning_effort\":\"high\"") != NULL);
    free(j1);

    /* Request override to "medium" (alias "Med") */
    req.reasoning_effort = "Med";
    char *j2 = a7_ai_build_chat_json(&cfg, &req);
    assert(j2 && strstr(j2, "\"reasoning_effort\":\"medium\"") != NULL);
    free(j2);

    /* Request override to "low" */
    req.reasoning_effort = "low";
    char *j3 = a7_ai_build_chat_json(&cfg, &req);
    assert(j3 && strstr(j3, "\"reasoning_effort\":\"low\"") != NULL);
    free(j3);

    /* Request override to "off" or "" must omit reasoning_effort */
    req.reasoning_effort = "off";
    char *j4 = a7_ai_build_chat_json(&cfg, &req);
    assert(j4 && strstr(j4, "reasoning_effort") == NULL);
    free(j4);

    assert(a7_ai_config_parse(
        "base_url=https://api.openai.com/v1\napi_key=sk-12345678\nmodel=gpt-4o\nreasoning_effort=none\n", &cfg));
    assert(strcmp(cfg.reasoning_effort, "off") == 0);
    req.reasoning_effort = NULL;
    char *j5 = a7_ai_build_chat_json(&cfg, &req);
    assert(j5 && strstr(j5, "reasoning_effort") == NULL);
    free(j5);

    /* 2. SSE streaming <think>...</think> split across tiny chunks + delta.reasoning alias */
    const char *sse_think =
        "data: {\"model\":\"qwen3\",\"choices\":[{\"delta\":{\"content\":\"<th\"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"ink>先推\"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"导一步</th\"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"ink>正式答案：x=2\"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"reasoning\":\"补充思考\"},\"finish_reason\":\"stop\"}]}\n\n"
        "data: [DONE]\n\n";
    ut_sse_ctx_t sctx;
    memset(&sctx, 0, sizeof(sctx));
    a7_ai_sse_t *sse = a7_ai_sse_create(ut_sse_cb, &sctx);
    assert(sse != NULL);
    size_t slen = strlen(sse_think);
    for (size_t off = 0; off < slen; off += 7u) {
        size_t take = (off + 7u <= slen) ? 7u : (slen - off);
        assert(a7_ai_sse_feed(sse, sse_think + off, take));
    }
    a7_ai_result_t ares;
    memset(&ares, 0, sizeof(ares));
    assert(a7_ai_sse_finish(sse, &ares));
    assert(sctx.got_done);
    assert(ares.reasoning_content && strcmp(ares.reasoning_content, "先推导一步补充思考") == 0);
    assert(ares.content && strcmp(ares.content, "正式答案：x=2") == 0);
    assert(strcmp(sctx.r_acc, "先推导一步补充思考") == 0);
    assert(strcmp(sctx.acc, "正式答案：x=2") == 0);
    a7_ai_result_free(&ares);
    a7_ai_sse_destroy(sse);

    /* Partial non-tag '<' flushed cleanly at stream end */
    memset(&sctx, 0, sizeof(sctx));
    sse = a7_ai_sse_create(ut_sse_cb, &sctx);
    const char *sse_lt =
        "data: {\"choices\":[{\"delta\":{\"content\":\"a<b and <th\"}}]}\n\n"
        "data: [DONE]\n\n";
    assert(a7_ai_sse_feed(sse, sse_lt, strlen(sse_lt)));
    memset(&ares, 0, sizeof(ares));
    assert(a7_ai_sse_finish(sse, &ares));
    assert(ares.content && strcmp(ares.content, "a<b and <th") == 0);
    a7_ai_result_free(&ares);
    a7_ai_sse_destroy(sse);

    /* 3. Block math rendering via libtexprintf + streaming incomplete formula safety */
    char *mb1 = a7_ai_math_render_block("\\frac{a+b}{c+d}", 44);
    assert(mb1 && mb1[0] != '\0');
    assert(strstr(mb1, "a") != NULL && strstr(mb1, "d") != NULL);
    free(mb1);

    char *mb2 = a7_ai_math_render_block("\\sqrt{x^2+1}", 44);
    assert(mb2 && mb2[0] != '\0');
    assert(strstr(mb2, "x") != NULL && strstr(mb2, "1") != NULL);
    free(mb2);

    char *mb3 = a7_ai_math_render_block("\\sum_{i=1}^n i", 44);
    assert(mb3 && mb3[0] != '\0');
    free(mb3);

    /* Unclosed streaming formulas must never crash and must yield readable text */
    char *mb4 = a7_ai_math_render_block("\\frac{1}{2", 44);
    assert(mb4 && mb4[0] != '\0' && strstr(mb4, "1") != NULL && strstr(mb4, "2") != NULL);
    free(mb4);

    char *mb5 = a7_ai_math_render_block("\\sqrt{x^2 + \\", 44);
    assert(mb5 && mb5[0] != '\0' && strstr(mb5, "x") != NULL);
    free(mb5);

    /* 4. Inline math rendering: single-line compact Unicode */
    char *mi1 = a7_ai_math_render_inline("x^2 + y_1 \\le \\sqrt{a+b} \\to \\infty");
    assert(mi1 && strchr(mi1, '\n') == NULL);
    assert(strstr(mi1, "²") != NULL && strstr(mi1, "₁") != NULL);
    assert(strstr(mi1, "≤") != NULL && strstr(mi1, "√") != NULL);
    assert(strstr(mi1, "→") != NULL && strstr(mi1, "∞") != NULL);
    free(mi1);

    char *mi2 = a7_ai_math_render_inline("\\frac{\\alpha + \\beta}{2}");
    assert(mi2 && strchr(mi2, '\n') == NULL);
    assert(strstr(mi2, "α") != NULL && strstr(mi2, "β") != NULL && strstr(mi2, "/") != NULL);
    free(mi2);

    /* 5. Streaming Markdown preprocessor */
    char *mp1 = a7_ai_md_prepare_streaming("```c\nint x = 1; // \\[raw\\]");
    assert(mp1 != NULL);
    assert(strstr(mp1, "\\[raw\\]") != NULL); /* Untouched inside code fence */
    assert(strstr(mp1, "\n```") != NULL);     /* Auto-closed trailing fence */
    free(mp1);

    char *mp2 = a7_ai_md_prepare_streaming("求解 \\(x^2=4\\) 和 **重点");
    assert(mp2 != NULL);
    assert(strstr(mp2, "$x^2=4$") != NULL);
    assert(strstr(mp2, "**重点**") != NULL);
    free(mp2);

    char *mp3 = a7_ai_md_prepare_streaming("公式：\n\\[\\frac{1}{2");
    assert(mp3 != NULL);
    assert(strstr(mp3, "$$\\frac{1}{2") != NULL);
    assert(strstr(mp3, "\n$$") != NULL);
    free(mp3);

    /* 6. Study scenes & multi-session store roundtrip */
    assert(a7_ai_scene_count() == 4u);
    assert(strcmp(a7_ai_scene_name(A7_AI_SCENE_SOLVE), "搜题") == 0);
    assert(strcmp(a7_ai_scene_name(A7_AI_SCENE_TRANSLATE), "中英翻译") == 0);
    assert(strcmp(a7_ai_scene_name(A7_AI_SCENE_VOCAB), "词汇精讲") == 0);
    assert(strcmp(a7_ai_scene_name(A7_AI_SCENE_FREE), "自由问答") == 0);
    for (size_t i = 0; i < a7_ai_scene_count(); i++) {
        const char *pr = a7_ai_scene_prompt((a7_ai_scene_t)i);
        assert(pr && pr[0] != '\0');
    }

    const char *sdir = "/tmp/a7_ut_ai_sessions_v11";
    a7_ai_session_t s1, s2, loaded;
    assert(a7_ai_store_create(sdir, A7_AI_SCENE_SOLVE, NULL, &s1));
    assert(s1.id[0] != '\0' && s1.scene == A7_AI_SCENE_SOLVE);
    assert(a7_ai_session_append_msg(&s1, A7_AI_ROLE_USER,
                                    "解一元二次方程 x^2 - 5x + 6 = 0", NULL,
                                    "/userdisk/a7os/scans/q1.png", 0, 0));
    /* First user message automatically sets readable session title */
    assert(strstr(s1.title, "解一元二次方程") != NULL);
    assert(a7_ai_session_append_msg(&s1, A7_AI_ROLE_ASSISTANT,
                                    "答案：$x_1=2, x_2=3$", "因式分解 (x-2)(x-3)=0",
                                    NULL, 820, 64));
    assert(a7_ai_store_save(sdir, &s1));

    /* Verify 0600 file permissions */
    char spath[256];
    snprintf(spath, sizeof(spath), "%s/%s.json", sdir, s1.id);
    struct stat st_s;
    assert(stat(spath, &st_s) == 0 && (st_s.st_mode & 0777) == 0600);

    assert(a7_ai_store_load(sdir, s1.id, &loaded));
    assert(strcmp(loaded.id, s1.id) == 0);
    assert(strcmp(loaded.title, s1.title) == 0);
    assert(loaded.scene == A7_AI_SCENE_SOLVE);
    assert(loaded.msg_count == 2u);
    assert(loaded.msgs[0].role == A7_AI_ROLE_USER);
    assert(strcmp(loaded.msgs[0].image_path, "/userdisk/a7os/scans/q1.png") == 0);
    assert(loaded.msgs[1].role == A7_AI_ROLE_ASSISTANT);
    assert(strcmp(loaded.msgs[1].content, "答案：$x_1=2, x_2=3$") == 0);
    assert(loaded.msgs[1].reasoning && strcmp(loaded.msgs[1].reasoning, "因式分解 (x-2)(x-3)=0") == 0);
    assert(loaded.msgs[1].think_ms == 820u && loaded.msgs[1].tokens == 64);
    a7_ai_session_free(&loaded);

    assert(a7_ai_store_create(sdir, A7_AI_SCENE_VOCAB, "词汇测试", &s2));
    s2.updated_ms = s1.updated_ms + 1000ULL;
    assert(a7_ai_store_save(sdir, &s2));

    a7_ai_session_meta_t metas[8];
    size_t mcnt = a7_ai_store_list(sdir, metas, 8);
    assert(mcnt == 2u);
    assert(strcmp(metas[0].id, s2.id) == 0 && metas[0].scene == A7_AI_SCENE_VOCAB);
    assert(strcmp(metas[1].id, s1.id) == 0 && metas[1].msg_count == 2u);

    a7_ai_session_clear(&s1);
    assert(s1.msg_count == 0u);
    assert(a7_ai_store_delete(sdir, s1.id));
    assert(a7_ai_store_delete(sdir, s2.id));
    assert(!a7_ai_store_delete(sdir, "../evil"));
    assert(a7_ai_store_list(sdir, metas, 8) == 0u);
    (void)rmdir(sdir);
    a7_ai_session_free(&s1);
    a7_ai_session_free(&s2);
}

static int64_t make_bj_unix_utc(int year, int mon, int mday, int hour, int min) {
    struct tm t;
    memset(&t, 0, sizeof(t));
    t.tm_year = year - 1900;
    t.tm_mon  = mon - 1;
    t.tm_mday = mday;
    t.tm_hour = hour;
    t.tm_min  = min;
    t.tm_sec  = 0;
    return (int64_t)timegm(&t) - 8LL * 3600LL;
}

static void test_v12_deepseek_protocol_tools_and_pricing(void) {
    /* 1. Endpoint detection, origin URL normalization & new config defaults/overrides */
    assert(a7_ai_is_deepseek_url("https://api.deepseek.com/v1"));
    assert(a7_ai_is_deepseek_url("https://API.DEEPSEEK.COM/v1/"));
    assert(!a7_ai_is_deepseek_url("https://api.openai.com/v1"));

    char u[320] = {0};
    assert(a7_ai_build_origin_url("https://api.deepseek.com/v1", "/v1/tools/ocr", u, sizeof(u)));
    assert(strcmp(u, "https://api.deepseek.com/v1/tools/ocr") == 0);
    assert(a7_ai_build_origin_url("https://api.deepseek.com/v1/", "/v1/tools/asr", u, sizeof(u)));
    assert(strcmp(u, "https://api.deepseek.com/v1/tools/asr") == 0);
    assert(a7_ai_build_origin_url("https://api.deepseek.com/v1", "/user/balance", u, sizeof(u)));
    assert(strcmp(u, "https://api.deepseek.com/user/balance") == 0);
    assert(a7_ai_build_origin_url("https://api.deepseek.com/v1/chat/completions", "/user/balance", u, sizeof(u)));
    assert(strcmp(u, "https://api.deepseek.com/user/balance") == 0);

    a7_ai_config_t cfg;
    assert(a7_ai_config_parse(
        "base_url=https://api.deepseek.com/v1\n"
        "api_key=sk-dummy-unit-test-only\n"
        "model=deepseek-flash\n"
        "vision_model=deepseek-flash\n"
        "reasoning_effort=max\n", &cfg));
    /* Old configs without explicit flags default all 4 DeepSeek toggles to true */
    assert(cfg.web_search && cfg.web_fetch && cfg.cloud_ocr && cfg.cloud_asr);
    assert(strcmp(cfg.reasoning_effort, "max") == 0);

    a7_ai_message_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.role = A7_AI_ROLE_USER;
    msg.content = "查一下今天的新闻";

    a7_ai_request_t req;
    a7_ai_request_init(&req);
    req.messages = &msg;
    req.message_count = 1;

    /* DeepSeek: thinking enabled + max + both web_search & read_url */
    char *j_max = a7_ai_build_chat_json(&cfg, &req);
    assert(j_max != NULL);
    assert(strstr(j_max, "\"thinking\":{\"type\":\"enabled\"}") != NULL);
    assert(strstr(j_max, "\"reasoning_effort\":\"max\"") != NULL);
    assert(strstr(j_max, "\"tools\":[{\"type\":\"deepseek_web_search\"},{\"type\":\"deepseek_read_url\"}]") != NULL);
    free(j_max);

    /* DeepSeek: medium maps to high, only web_search enabled */
    req.reasoning_effort = "medium";
    req.enable_web_search = 1;
    req.enable_web_fetch = 0;
    char *j_med = a7_ai_build_chat_json(&cfg, &req);
    assert(j_med != NULL);
    assert(strstr(j_med, "\"thinking\":{\"type\":\"enabled\"}") != NULL);
    assert(strstr(j_med, "\"reasoning_effort\":\"high\"") != NULL);
    assert(strstr(j_med, "\"tools\":[{\"type\":\"deepseek_web_search\"}]") != NULL);
    assert(strstr(j_med, "deepseek_read_url") == NULL);
    free(j_med);

    /* DeepSeek: low + only web_fetch */
    req.reasoning_effort = "low";
    req.enable_web_search = 0;
    req.enable_web_fetch = 1;
    char *j_low = a7_ai_build_chat_json(&cfg, &req);
    assert(j_low != NULL);
    assert(strstr(j_low, "\"thinking\":{\"type\":\"enabled\"}") != NULL);
    assert(strstr(j_low, "\"reasoning_effort\":\"low\"") != NULL);
    assert(strstr(j_low, "\"tools\":[{\"type\":\"deepseek_read_url\"}]") != NULL);
    assert(strstr(j_low, "deepseek_web_search") == NULL);
    free(j_low);

    /* DeepSeek: off -> thinking disabled, omit reasoning_effort, both tools off -> omit tools */
    req.reasoning_effort = "off";
    req.enable_web_search = 0;
    req.enable_web_fetch = 0;
    char *j_off = a7_ai_build_chat_json(&cfg, &req);
    assert(j_off != NULL);
    assert(strstr(j_off, "\"thinking\":{\"type\":\"disabled\"}") != NULL);
    assert(strstr(j_off, "reasoning_effort") == NULL);
    assert(strstr(j_off, "\"tools\"") == NULL);
    free(j_off);

    /* Config parse explicit disable */
    assert(a7_ai_config_parse(
        "base_url=https://api.deepseek.com/v1\n"
        "api_key=sk-dummy-unit-test-only\n"
        "model=deepseek-flash\n"
        "web_search=0\nweb_fetch=0\ncloud_ocr=0\ncloud_asr=0\n", &cfg));
    assert(!cfg.web_search && !cfg.web_fetch && !cfg.cloud_ocr && !cfg.cloud_asr);

    /* 2. Oversized (~48 KiB) DeepSeek server_tool_event SSE streaming test */
    const size_t pad_sz = 48u * 1024u;
    char *pad = (char *)malloc(pad_sz + 1u);
    assert(pad != NULL);
    memset(pad, 'A', pad_sz);
    pad[pad_sz] = '\0';

    size_t sse_cap = pad_sz + 2048u;
    char *big_sse = (char *)malloc(sse_cap);
    assert(big_sse != NULL);
    int n_sse = snprintf(
        big_sse, sse_cap,
        "data: {\"id\":\"ds-1\",\"model\":\"deepseek-flash\",\"choices\":[{\"index\":0,\"delta\":{\"server_tool_event\":{\"type\":\"call_started\",\"tool\":\"deepseek_web_search\",\"query\":\"test\"}}}]}\n\n"
        "data: {\"id\":\"ds-1\",\"choices\":[{\"index\":0,\"delta\":{\"server_tool_event\":{\"type\":\"call_started\",\"tool\":\"deepseek_read_url\",\"url\":\"https://example.com\"}}}]}\n\n"
        "data: {\"id\":\"ds-1\",\"server_tool_event\":{\"type\":\"call_completed\",\"tool\":\"deepseek_web_search\",\"payload\":\"%s\"}}\n\n"
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"reasoning_content\":\"结合搜索结果\"}}]}\n\n"
        "data: {\"choices\":[{\"index\":0,\"delta\":{\"content\":\"结论已确认\"},\"finish_reason\":\"stop\"}],\"usage\":{\"prompt_tokens\":20,\"completion_tokens\":8,\"total_tokens\":28}}\n\n"
        "data: [DONE]\n\n",
        pad);
    assert(n_sse > (int)pad_sz);
    free(pad);

    ut_sse_ctx_t sctx;
    memset(&sctx, 0, sizeof(sctx));
    a7_ai_sse_t *sse = a7_ai_sse_create(ut_sse_cb, &sctx);
    assert(sse != NULL);
    for (size_t off = 0; off < (size_t)n_sse; off += 137u) {
        size_t take = (off + 137u <= (size_t)n_sse) ? 137u : ((size_t)n_sse - off);
        assert(a7_ai_sse_feed(sse, big_sse + off, take));
    }
    a7_ai_result_t ares;
    memset(&ares, 0, sizeof(ares));
    assert(a7_ai_sse_finish(sse, &ares));
    assert(sctx.got_done);
    assert(sctx.tool_events == 3);
    assert(strcmp(sctx.tool_log, "正在联网搜索...|正在抓取网页...|联网检索完成") == 0);
    assert(ares.reasoning_content && strcmp(ares.reasoning_content, "结合搜索结果") == 0);
    assert(ares.content && strcmp(ares.content, "结论已确认") == 0);
    assert(ares.total_tokens == 28);
    a7_ai_result_free(&ares);
    a7_ai_sse_destroy(sse);
    free(big_sse);

    /* 3. DeepSeek /user/balance, /v1/tools/ocr, /v1/tools/asr JSON response parsers */
    a7_ai_balance_t bal;
    memset(&bal, 0, sizeof(bal));
    assert(a7_ai_parse_deepseek_balance_json(
        "{\"is_available\":true,\"balance_infos\":["
        "{\"currency\":\"USD\",\"total_balance\":\"1.50\",\"granted_balance\":\"0.50\",\"topped_up_balance\":\"1.00\"},"
        "{\"currency\":\"CNY\",\"total_balance\":\"9.98\",\"granted_balance\":\"0.00\",\"topped_up_balance\":\"9.98\"}]}",
        &bal));
    assert(bal.ok && bal.is_available);
    assert(strcmp(bal.currency, "CNY") == 0);
    assert(strcmp(bal.total_balance, "9.98") == 0);
    assert(strcmp(bal.granted_balance, "0.00") == 0);
    assert(strcmp(bal.topped_up_balance, "9.98") == 0);
    assert(strcmp(bal.usd_total_balance, "1.50") == 0);

    /* USD-only fallback */
    memset(&bal, 0, sizeof(bal));
    assert(a7_ai_parse_deepseek_balance_json(
        "{\"is_available\":true,\"balance_infos\":[{\"currency\":\"USD\",\"total_balance\":\"4.20\",\"granted_balance\":\"1.20\",\"topped_up_balance\":\"3.00\"}]}",
        &bal));
    assert(bal.ok && strcmp(bal.currency, "USD") == 0 && strcmp(bal.total_balance, "4.20") == 0);

    /* OCR multi-page response */
    a7_ai_ocr_result_t ocr;
    memset(&ocr, 0, sizeof(ocr));
    assert(a7_ai_parse_deepseek_ocr_json(
        "{\"pages\":[{\"index\":0,\"text\":\"已知 $x^2-5x+6=0$\"},{\"index\":1,\"text\":\"求 $x$ 的值\"}],"
        "\"usage\":{\"total_tokens\":148}}",
        &ocr));
    assert(ocr.ok && ocr.page_count == 2 && ocr.total_tokens == 148);
    assert(ocr.text && strcmp(ocr.text, "已知 $x^2-5x+6=0$\n\n求 $x$ 的值") == 0);
    a7_ai_ocr_result_free(&ocr);

    /* ASR response */
    a7_ai_asr_result_t asr;
    memset(&asr, 0, sizeof(asr));
    assert(a7_ai_parse_deepseek_asr_json(
        "{\"text\":\"  帮我讲解勾股定理  \",\"duration_ms\":2450}",
        &asr));
    assert(asr.ok && asr.duration_ms == 2450);
    assert(strcmp(asr.text, "帮我讲解勾股定理") == 0);

    /* 4. DeepSeek Beijing (UTC+8) peak/off-peak pricing calculator boundary tests */
    /* 2026-06-01 is Monday, 2026-06-06 is Saturday */
    a7_ai_pricing_info_t pi;

    /* Monday 10:30 BJ -> PEAK */
    int64_t t_mon_1030 = make_bj_unix_utc(2026, 6, 1, 10, 30);
    a7_ai_deepseek_pricing_now("deepseek-flash", t_mon_1030, &pi);
    assert(pi.is_peak && !pi.is_pro);
    assert(pi.beijing_wday == 1 && pi.beijing_hour == 10 && pi.beijing_min == 30);
    assert(fabs(pi.cache_hit_price - 0.04) < 1e-6);
    assert(fabs(pi.cache_miss_price - 2.00) < 1e-6);
    assert(fabs(pi.output_price - 8.00) < 1e-6);
    assert(strstr(pi.period_label, "高峰") != NULL);
    assert(strstr(pi.next_switch_hint, "12:00") != NULL);

    /* Same Monday 10:30 BJ for deepseek-v4-pro -> PEAK pro rates */
    a7_ai_deepseek_pricing_now("deepseek-v4-pro", t_mon_1030, &pi);
    assert(pi.is_peak && pi.is_pro);
    assert(fabs(pi.cache_hit_price - 0.30) < 1e-6);
    assert(fabs(pi.cache_miss_price - 9.00) < 1e-6);
    assert(fabs(pi.output_price - 27.00) < 1e-6);

    /* Monday 13:00 BJ -> OFF-PEAK (50% off) */
    int64_t t_mon_1300 = make_bj_unix_utc(2026, 6, 1, 13, 0);
    a7_ai_deepseek_pricing_now("deepseek-flash", t_mon_1300, &pi);
    assert(!pi.is_peak);
    assert(fabs(pi.cache_hit_price - 0.02) < 1e-6);
    assert(fabs(pi.cache_miss_price - 1.00) < 1e-6);
    assert(fabs(pi.output_price - 4.00) < 1e-6);
    assert(strstr(pi.period_label, "谷时") != NULL);
    assert(strstr(pi.next_switch_hint, "14:00") != NULL);

    /* Monday 15:00 BJ -> PEAK */
    int64_t t_mon_1500 = make_bj_unix_utc(2026, 6, 1, 15, 0);
    a7_ai_deepseek_pricing_now("deepseek-flash", t_mon_1500, &pi);
    assert(pi.is_peak);
    assert(strstr(pi.next_switch_hint, "18:00") != NULL);

    /* Monday 22:00 BJ -> OFF-PEAK */
    int64_t t_mon_2200 = make_bj_unix_utc(2026, 6, 1, 22, 0);
    a7_ai_deepseek_pricing_now("deepseek-v4-pro", t_mon_2200, &pi);
    assert(!pi.is_peak && pi.is_pro);
    assert(fabs(pi.cache_hit_price - 0.15) < 1e-6);
    assert(fabs(pi.cache_miss_price - 4.50) < 1e-6);
    assert(fabs(pi.output_price - 13.50) < 1e-6);
    assert(strstr(pi.next_switch_hint, "09:00") != NULL);

    /* Saturday 10:30 BJ -> OFF-PEAK all weekend */
    int64_t t_sat_1030 = make_bj_unix_utc(2026, 6, 6, 10, 30);
    a7_ai_deepseek_pricing_now("deepseek-flash", t_sat_1030, &pi);
    assert(!pi.is_peak && pi.beijing_wday == 6);
    assert(fabs(pi.output_price - 4.00) < 1e-6);
    assert(strstr(pi.next_switch_hint, "09:00") != NULL);

    /* Exact minute boundaries: Mon 09:00 (peak), Mon 12:00 (off), Mon 14:00 (peak), Mon 18:00 (off) */
    a7_ai_deepseek_pricing_now("deepseek-flash", make_bj_unix_utc(2026, 6, 1, 9, 0), &pi);
    assert(pi.is_peak);
    a7_ai_deepseek_pricing_now("deepseek-flash", make_bj_unix_utc(2026, 6, 1, 12, 0), &pi);
    assert(!pi.is_peak);
    a7_ai_deepseek_pricing_now("deepseek-flash", make_bj_unix_utc(2026, 6, 1, 14, 0), &pi);
    assert(pi.is_peak);
    a7_ai_deepseek_pricing_now("deepseek-flash", make_bj_unix_utc(2026, 6, 1, 18, 0), &pi);
    assert(!pi.is_peak);
}

static void test_v13_deepseek_chatbot_features(void) {
    /* 1. Conversation title: request serialization + delta.title & message.title parsing */
    a7_ai_config_t ds_cfg, oai_cfg;
    assert(a7_ai_config_parse(
        "base_url=https://api.deepseek.com/v1\n"
        "api_key=sk-dummy-unit-test-only\n"
        "model=deepseek-flash\n"
        "web_search=0\nweb_fetch=0\n", &ds_cfg));
    assert(a7_ai_config_parse(
        "base_url=https://api.openai.com/v1\n"
        "api_key=sk-dummy-unit-test-only\n"
        "model=gpt-4o-mini\n", &oai_cfg));

    a7_ai_message_t msgs[3];
    memset(msgs, 0, sizeof(msgs));
    msgs[0].role = A7_AI_ROLE_SYSTEM;
    msgs[0].content = "你是学习助手";
    msgs[1].role = A7_AI_ROLE_LATEST_REMINDER;
    msgs[1].content = "2026-12-30,星期三,,App,中文";
    msgs[2].role = A7_AI_ROLE_USER;
    msgs[2].content = "解释牛顿第二定律";

    a7_ai_request_t req;
    a7_ai_request_init(&req);
    req.messages = msgs;
    req.message_count = 3;
    req.enable_title = true;

    char *j_ds = a7_ai_build_chat_json(&ds_cfg, &req);
    assert(j_ds != NULL);
    assert(strstr(j_ds, "\"title\":{\"enabled\":true}") != NULL);
    assert(strstr(j_ds, "\"role\":\"latest_reminder\",\"content\":\"2026-12-30,星期三,,App,中文\"") != NULL);
    free(j_ds);

    /* Non-DeepSeek endpoint must NOT emit DeepSeek-only title object */
    char *j_oai = a7_ai_build_chat_json(&oai_cfg, &req);
    assert(j_oai != NULL);
    assert(strstr(j_oai, "\"title\"") == NULL);
    free(j_oai);

    /* DeepSeek with enable_title=false must NOT emit title object */
    req.enable_title = false;
    char *j_ds_notitle = a7_ai_build_chat_json(&ds_cfg, &req);
    assert(j_ds_notitle != NULL);
    assert(strstr(j_ds_notitle, "\"title\"") == NULL);
    free(j_ds_notitle);

    /* Non-streaming message.title parsing */
    a7_ai_result_t *res = (a7_ai_result_t *)calloc(1, sizeof(*res));
    assert(res != NULL);
    const char *sync_title_json =
        "{\"id\":\"chat-t1\",\"model\":\"deepseek-flash\","
        "\"choices\":[{\"index\":0,\"message\":{\"role\":\"assistant\","
        "\"title\":\"牛顿第二定律解析\",\"content\":\"F = ma\"},\"finish_reason\":\"stop\"}]}";
    assert(a7_ai_parse_chat_json(sync_title_json, res));
    assert(strcmp(res->title, "牛顿第二定律解析") == 0);
    assert(res->content && strcmp(res->content, "F = ma") == 0);
    a7_ai_result_free(res);

    /* Streaming delta.title parsing (multi-chunk) */
    ut_sse_ctx_t sctx;
    memset(&sctx, 0, sizeof(sctx));
    a7_ai_sse_t *sse = a7_ai_sse_create(ut_sse_cb, &sctx);
    assert(sse != NULL);
    const char *sse_title =
        "data: {\"model\":\"deepseek-flash\",\"choices\":[{\"delta\":{\"title\":\"牛顿第二\"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"title\":\"定律讲解\"}}]}\n\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"加速度与合力成正比\"},\"finish_reason\":\"stop\"}]}\n\n"
        "data: [DONE]\n\n";
    assert(a7_ai_sse_feed(sse, sse_title, strlen(sse_title)));
    memset(res, 0, sizeof(*res));
    assert(a7_ai_sse_finish(sse, res));
    assert(strcmp(sctx.title_acc, "牛顿第二定律讲解") == 0);
    assert(strcmp(res->title, "牛顿第二定律讲解") == 0);
    assert(res->content && strcmp(res->content, "加速度与合力成正比") == 0);
    a7_ai_result_free(res);
    a7_ai_sse_destroy(sse);

    /* 2. latest_reminder role name & Beijing time (UTC+8) formatter */
    assert(strcmp(a7_ai_role_name(A7_AI_ROLE_LATEST_REMINDER), "latest_reminder") == 0);

    char rem[96] = {0};
    /* 2026-12-30 09:00 BJ (Wednesday) */
    a7_ai_format_latest_reminder(make_bj_unix_utc(2026, 12, 30, 9, 0), "", rem, sizeof(rem));
    assert(strcmp(rem, "2026-12-30,星期三,,App,中文") == 0);

    /* Explicit location + UTC->UTC+8 day rollover (2026-12-30 01:30 BJ = 2026-12-29 17:30 UTC) */
    a7_ai_format_latest_reminder(make_bj_unix_utc(2026, 12, 30, 1, 30), "北京", rem, sizeof(rem));
    assert(strcmp(rem, "2026-12-30,星期三,北京,App,中文") == 0);

    /* Verify all 7 Chinese weekdays (2026-06-07 is Sunday .. 2026-06-13 is Saturday) */
    static const char *const k_exp_days[7] = {
        "2026-06-07,星期日,,App,中文",
        "2026-06-08,星期一,,App,中文",
        "2026-06-09,星期二,,App,中文",
        "2026-06-10,星期三,,App,中文",
        "2026-06-11,星期四,,App,中文",
        "2026-06-12,星期五,,App,中文",
        "2026-06-13,星期六,,App,中文",
    };
    for (int d = 0; d < 7; d++) {
        a7_ai_format_latest_reminder(make_bj_unix_utc(2026, 6, 7 + d, 12, 0), NULL, rem, sizeof(rem));
        assert(strcmp(rem, k_exp_days[d]) == 0);
    }

    /* 3. server_tool_event sources extraction, URL deduplication & 8-item cap */
    const char *sse_sources =
        "data: {\"model\":\"deepseek-flash\",\"choices\":[{\"delta\":{\"server_tool_event\":"
        "{\"type\":\"call_completed\",\"tool\":\"deepseek_web_search\",\"sources\":["
        "{\"title\":\"勾股定理详解\",\"site_name\":\"维基百科\",\"url\":\"https://zh.wikipedia.org/wiki/pythagoras\"},"
        "{\"title\":\"重复链接应跳过\",\"site_name\":\"重复站\",\"url\":\"https://zh.wikipedia.org/wiki/pythagoras\"},"
        "{\"title\":\"初中几何公式大全\",\"site_name\":\"学科网\",\"url\":\"https://xkw.com/geo\"},"
        "{\"title\":\"无URL条目应忽略\",\"site_name\":\"忽略\",\"url\":\"\"}"
        "]}}}]}\n\n"
        "data: {\"server_tool_event\":{\"type\":\"call_completed\",\"result\":{\"sources\":["
        "{\"title\":\"数学竞赛题库\",\"site_name\":\"奥数网\",\"url\":\"https://aoshu.com/1\"},"
        "{\"title\":\"来源4\",\"site_name\":\"站4\",\"url\":\"https://s4.example/4\"},"
        "{\"title\":\"来源5\",\"site_name\":\"站5\",\"url\":\"https://s5.example/5\"},"
        "{\"title\":\"来源6\",\"site_name\":\"站6\",\"url\":\"https://s6.example/6\"},"
        "{\"title\":\"来源7\",\"site_name\":\"站7\",\"url\":\"https://s7.example/7\"},"
        "{\"title\":\"来源8\",\"site_name\":\"站8\",\"url\":\"https://s8.example/8\"},"
        "{\"title\":\"超出上限9\",\"site_name\":\"站9\",\"url\":\"https://s9.example/9\"}"
        "]}}}\n\n"
        "data: {\"choices\":[{\"delta\":{\"content\":\"根据检索结果回答\"},\"finish_reason\":\"stop\"}]}\n\n"
        "data: [DONE]\n\n";

    memset(&sctx, 0, sizeof(sctx));
    sse = a7_ai_sse_create(ut_sse_cb, &sctx);
    assert(sse != NULL);
    assert(a7_ai_sse_feed(sse, sse_sources, strlen(sse_sources)));
    memset(res, 0, sizeof(*res));
    assert(a7_ai_sse_finish(sse, res));
    assert(res->source_count == A7_AI_MAX_SOURCES);
    assert(strcmp(res->sources[0].site_name, "维基百科") == 0);
    assert(strcmp(res->sources[0].title, "勾股定理详解") == 0);
    assert(strcmp(res->sources[0].url, "https://zh.wikipedia.org/wiki/pythagoras") == 0);
    assert(strcmp(res->sources[1].site_name, "学科网") == 0);
    assert(strcmp(res->sources[1].url, "https://xkw.com/geo") == 0);
    assert(strcmp(res->sources[2].site_name, "奥数网") == 0);
    assert(strcmp(res->sources[7].url, "https://s8.example/8") == 0);
    a7_ai_sse_destroy(sse);

    /* Session store roundtrip for message sources & pop_last */
    const char *sdir = "/tmp/a7_ut_ai_sessions_v13";
    a7_ai_session_t sess, loaded;
    assert(a7_ai_store_create(sdir, A7_AI_SCENE_FREE, "来源测试", &sess));
    assert(a7_ai_session_append_msg(&sess, A7_AI_ROLE_USER, "查勾股定理", NULL, NULL, 0, 0));
    assert(a7_ai_session_append_msg(&sess, A7_AI_ROLE_ASSISTANT, "回答正文", NULL, NULL, 0, 32));
    assert(a7_ai_session_set_msg_sources(&sess, 1u, res->sources, 2u));
    assert(a7_ai_store_save(sdir, &sess));
    assert(a7_ai_store_load(sdir, sess.id, &loaded));
    assert(loaded.msg_count == 2u);
    assert(loaded.msgs[1].source_count == 2u);
    assert(strcmp(loaded.msgs[1].sources[0].site_name, "维基百科") == 0);
    assert(strcmp(loaded.msgs[1].sources[1].title, "初中几何公式大全") == 0);
    assert(a7_ai_session_pop_last(&loaded));
    assert(loaded.msg_count == 1u && loaded.msgs[0].role == A7_AI_ROLE_USER);
    a7_ai_session_free(&loaded);
    assert(a7_ai_store_delete(sdir, sess.id));
    (void)rmdir(sdir);
    a7_ai_session_free(&sess);
    a7_ai_result_free(res);

    /* 4. Content filter finish_reason propagation even when content is empty */
    memset(&sctx, 0, sizeof(sctx));
    sse = a7_ai_sse_create(ut_sse_cb, &sctx);
    const char *sse_filter =
        "data: {\"choices\":[{\"delta\":{\"content\":\"\"},\"finish_reason\":\"content_filter\"}]}\n\n"
        "data: [DONE]\n\n";
    assert(a7_ai_sse_feed(sse, sse_filter, strlen(sse_filter)));
    memset(res, 0, sizeof(*res));
    (void)a7_ai_sse_finish(sse, res);
    assert(strcmp(res->finish_reason, "content_filter") == 0);
    a7_ai_result_free(res);
    a7_ai_sse_destroy(sse);
    free(res);
}

static void test_v14_math_fractions_and_cache(void) {
    a7_ai_math_cache_clear();

    /* 1. Half-open intervals must NOT get a spurious trailing ']' */
    char *b_int = a7_ai_math_render_block("\\boxed{g(x)\\text{ 在 }[0,+\\infty)\\text{ 上单调递增}}", 44);
    assert(b_int && strstr(b_int, "[0,+∞)") != NULL);
    assert(strstr(b_int, "]]") == NULL);
    assert(strstr(b_int, "┌") != NULL && strstr(b_int, "┘") != NULL);
    free(b_int);

    /* 2. Braceless & nested fractions (\frac35, \dfrac43, \frac m2, \boxed) */
    char *b_fr = a7_ai_math_render_block("\\tan\\theta=\\frac{\\sin\\theta}{\\cos\\theta}=\\frac{-\\frac35}{\\frac45}=-\\frac34", 44);
    assert(b_fr && strstr(b_fr, "─") != NULL && strstr(b_fr, "sinθ") != NULL && strstr(b_fr, "cosθ") != NULL);
    free(b_fr);

    char *b_box = a7_ai_math_render_block("\\boxed{C.\\ -\\frac34}", 44);
    assert(b_box && strstr(b_box, "┌") != NULL && strstr(b_box, "─") != NULL && strstr(b_box, "3") != NULL && strstr(b_box, "4") != NULL);
    free(b_box);

    char *b_lg = a7_ai_math_render_block("2^{60}=10^{60\\lg 2}\\approx 10^{60\\times 0.3}=10^{18}", 44);
    assert(b_lg && strstr(b_lg, "2⁶⁰") != NULL && strstr(b_lg, "10¹⁸") != NULL);
    free(b_lg);

    /* 3. \not combinator, degree symbol & inline fraction denominator parens */
    char *i_not = a7_ai_math_render_inline("q\\not\\Rightarrow p");
    assert(i_not && strstr(i_not, "⇏") != NULL && strstr(i_not, "not") == NULL);
    free(i_not);

    char *i_deg = a7_ai_math_render_inline("\\sin 30^\\circ = \\dfrac12");
    assert(i_deg && strstr(i_deg, "30°") != NULL && strstr(i_deg, "1/2") != NULL);
    free(i_deg);

    char *i_den = a7_ai_math_render_inline("\\frac{-b}{2a}");
    assert(i_den && strstr(i_den, "/(2a)") != NULL);
    free(i_den);

    /* 4. Currency $ guard in streaming Markdown preprocessor */
    char *p_cur = a7_ai_md_prepare_streaming("价格约 $100 或 $200，公式 $x^2+1$ 正常。");
    assert(p_cur && strstr(p_cur, "\\$100") != NULL && strstr(p_cur, "$x^2+1$") != NULL);
    free(p_cur);

    /* 5. Thread-safe LRU math render cache hit verification */
    size_t h0 = 0, m0 = 0, e0 = 0;
    a7_ai_math_cache_stats(&h0, &m0, &e0);
    assert(e0 > 0);
    char *b_again = a7_ai_math_render_block("\\boxed{C.\\ -\\frac34}", 44);
    char *i_again = a7_ai_math_render_inline("q\\not\\Rightarrow p");
    assert(b_again && i_again);
    free(b_again);
    free(i_again);
    size_t h1 = 0, m1 = 0, e1 = 0;
    a7_ai_math_cache_stats(&h1, &m1, &e1);
    assert(h1 == h0 + 2u && m1 == m0);
    a7_ai_math_cache_clear();

    /* 6. Session store cache stats roundtrip persistence */
    const char *sdir = "/tmp/a7_ut_ai_sessions_v14";
    a7_ai_session_t s, ld;
    assert(a7_ai_store_create(sdir, A7_AI_SCENE_SOLVE, "缓存测试", &s));
    assert(a7_ai_session_append_msg(&s, A7_AI_ROLE_USER, "测试", NULL, NULL, 0, 0));
    assert(a7_ai_session_append_msg(&s, A7_AI_ROLE_ASSISTANT, "回答", NULL, NULL, 120, 420));
    assert(a7_ai_session_set_msg_cache_stats(&s, 1u, 3200, 2560));
    assert(a7_ai_store_save(sdir, &s));
    assert(a7_ai_store_load(sdir, s.id, &ld));
    assert(ld.msg_count == 2u);
    assert(ld.msgs[1].prompt_tokens == 3200 && ld.msgs[1].cache_hit_tokens == 2560);
    a7_ai_session_free(&ld);
    assert(a7_ai_store_delete(sdir, s.id));
    (void)rmdir(sdir);
    a7_ai_session_free(&s);
}

int main(void) {
    test_hal_rotate_corners_and_pitch();
    test_proc_stat_and_cpu_percent();
    test_meminfo();
    test_battery_uevent();
    test_cmdline_and_update_engine_slots();
    test_wifi_parsers();
    test_app_manifest();
    test_avb_ab_metadata();
    test_pull_down_gesture();
    test_scanner_calib_and_thumb();
    test_prefs_and_ipc_parser();
    test_files_module();
    test_sdk_ocr_asr_and_manifest_v1();
    test_v15_npu_back_overlay_and_files();
    test_v2_multiline_math_stitch_and_youdao_asr();
    test_v3_openai_api_sdk();
    test_v4_os_v2_calc_notes_dict_and_png();
    test_v5_srs_sm2_and_v21_prefs();
    test_v6_security_and_edge_cases();
    test_v7_ipc_storage_and_parsers();
    test_v8_hardening_and_lifecycle();
    test_v9_edge_cases_and_roundtrips();
    test_v10_rfc1918_srs_clamp_and_prefs_edges();
    test_v7_pinyin_clipboard_notify_and_cn_dict();
    test_v11_ai_client_core();
    test_v12_deepseek_protocol_tools_and_pricing();
    test_v13_deepseek_chatbot_features();
    test_v14_math_fractions_and_cache();
    printf("ALL CORE UNIT TESTS PASSED\n");
    return 0;
}
