#ifndef A7_SYS_HW_H
#define A7_SYS_HW_H

#include <stdbool.h>
#include <stdint.h>
#include "sys_hw_parse.h"

typedef struct {
    int cpu_pct;
    int cpu_freq_mhz;
    int npu_pct;        /* -1 if unavailable, 0..100 */
    int npu_freq_mhz;   /* 0 if unavailable */
    bool npu_on;        /* /proc/rknpu/power == "on" */
    int soc_temp_deci_c;
    a7_mem_info_t mem;
    a7_battery_info_t bat;
    a7_slot_info_t slot;
    bool adb_running;
    bool ssh_running;
    bool wifi_iface_up;
    bool is_stage2;
    int brightness;     /* 10..255 */
    int volume;         /* 0..30 */
    int proc_count;
} a7_hw_state_t;

void sys_hw_init(void);
void sys_hw_snapshot(a7_hw_state_t *out);

int  sys_hw_get_brightness(void);
bool sys_hw_set_brightness(int val);   /* clamps 10..255 -> /sys/class/backlight/backlight/brightness */

int  sys_hw_get_volume(void);          /* reads tinymix get 23 (DAC LINEOUT Volume 0..30) */
bool sys_hw_set_volume(int val);       /* clamps 0..30 -> tinymix set 23 <val> */

bool sys_hw_is_adb_running(void);
bool sys_hw_set_adb(bool enable);      /* starts/stops /usr/bin/adbd cleanly */

bool sys_hw_is_ssh_running(void);
bool sys_hw_set_ssh(bool enable);      /* starts/stops /usr/sbin/dropbear with persistent host key */

bool sys_hw_is_stage2(void);           /* true when active_slot == 'b' (rootfs_b) */
bool sys_hw_confirm_slot_b(void);      /* runs /usr/bin/update_engine --misc=now */
bool sys_hw_set_next_slot(char slot);  /* safely sets next boot slot ('a' or 'b') in misc AvbABData */
bool sys_hw_switch_to_stock(void);     /* Stage 1: runs /userdisk/a7os/bin/a7os-ctl restore &; Stage 2: set next slot 'a' + reboot */
void sys_hw_reboot(void);              /* Stage 2: keeps B slot for this reboot + /sbin/reboot */
void sys_hw_poweroff(void);            /* sync + /sbin/poweroff (next normal boot returns to Stock A) */

#endif
