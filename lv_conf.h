#ifndef LV_CONF_H
#define LV_CONF_H

/*====================
 * COLOR SETTINGS
 *====================*/
#define LV_COLOR_DEPTH 16

/*====================
 * STDLIB SETTINGS
 *====================*/
/* Static heap pool: 1 MiB is ample for 640x172 RGB565 shell without fragmentation */
#define LV_USE_STDLIB_MALLOC            LV_STDLIB_BUILTIN
#define LV_MEM_SIZE                     (2048U * 1024U)
#define LV_USE_STDLIB_STRING            LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF           LV_STDLIB_CLIB

/*====================
 * HAL & OS SETTINGS
 *====================*/
#define LV_DEF_REFR_PERIOD              16
#define LV_DPI_DEF                      160
#define LV_USE_OS                       LV_OS_NONE

/*====================
 * RENDERING
 *====================*/
#define LV_USE_DRAW_SW                  1
#define LV_DRAW_SW_SUPPORT_RGB565       1
#define LV_DRAW_SW_SUPPORT_RGB565A8     1
#define LV_DRAW_SW_SUPPORT_ARGB8888     1
#define LV_DRAW_SW_COMPLEX              1
#define LV_DRAW_SW_SHADOW_CACHE_SIZE    0
#define LV_USE_DRAW_SW_ASM              LV_DRAW_SW_ASM_NONE

/*====================
 * LOGGING & MONITORS
 *====================*/
#define LV_USE_LOG                      1
#define LV_LOG_LEVEL                    LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF                   1

#define LV_USE_SYSMON                   0
#define LV_USE_PERF_MONITOR             0
#define LV_USE_MEM_MONITOR              0
#define LV_USE_PROFILER                 0

/*====================
 * FONTS
 *====================*/
#define LV_FONT_MONTSERRAT_12           1
#define LV_FONT_MONTSERRAT_14           1
#define LV_FONT_MONTSERRAT_16           1
#define LV_FONT_MONTSERRAT_18           1
#define LV_FONT_MONTSERRAT_22           1
#define LV_FONT_DEFAULT                 &lv_font_montserrat_14

/*====================
 * WIDGETS
 *====================*/
/* Enabled widgets for A7-PenOS v1 (LV_USE_ARC is required by LV_USE_SPINNER in LVGL v9.2.2) */
#define LV_USE_ARC                      1
#define LV_USE_BAR                      1
#define LV_USE_BUTTON                   1
#define LV_USE_BUTTONMATRIX             1
#define LV_USE_IMAGE                    1
#define LV_USE_KEYBOARD                 1
#define LV_USE_LABEL                    1
#define LV_USE_LINE                     1
#define LV_USE_LIST                     1
#define LV_USE_MSGBOX                   1
#define LV_USE_SLIDER                   1
#define LV_USE_SPINNER                  1
#define LV_USE_SWITCH                   1
#define LV_USE_TEXTAREA                 1

/* Unused widgets disabled to keep liblvgl.a lean */
#define LV_USE_ANIMIMG                  0
#define LV_USE_CALENDAR                 0
#define LV_USE_CANVAS                   0
#define LV_USE_CHART                    0
#define LV_USE_CHECKBOX                 0
#define LV_USE_DROPDOWN                 0
#define LV_USE_IMAGEBUTTON              0
#define LV_USE_LED                      0
#define LV_USE_LOTTIE                   0
#define LV_USE_MENU                     0
#define LV_USE_ROLLER                   0
#define LV_USE_SCALE                    0
#define LV_USE_SPAN                     0
#define LV_USE_SPINBOX                  0
#define LV_USE_TABLE                    0
#define LV_USE_TABVIEW                  0
#define LV_USE_TILEVIEW                 0
#define LV_USE_WIN                      0

/*====================
 * THEMES & LAYOUTS
 *====================*/
#define LV_USE_FLEX                     1
#define LV_USE_GRID                     0
#define LV_USE_THEME_DEFAULT            1
#define LV_THEME_DEFAULT_DARK           1
#define LV_USE_THEME_SIMPLE             0
#define LV_USE_THEME_MONO               0

/*====================
 * 3RD PARTY LIBRARIES & DECODERS
 *====================*/
#define LV_USE_FS_STDIO                 0
#define LV_USE_FS_POSIX                 0
#define LV_USE_FS_WIN32                 0
#define LV_USE_FS_FATFS                 0
#define LV_USE_FS_MEMFS                 0
#define LV_USE_FS_LITTLEFS              0
#define LV_USE_FS_ARDUINO_ESP_LITTLEFS  0
#define LV_USE_FS_ARDUINO_SD            0

#define LV_USE_LODEPNG                  1
#define LV_USE_LIBPNG                   0
#define LV_USE_BMP                      0
#define LV_USE_TJPGD                    1
#define LV_USE_LIBJPEG_TURBO            0
#define LV_USE_GIF                      0
#define LV_USE_RLE                      0
#define LV_USE_QRCODE                   0
#define LV_USE_BARCODE                  0
#define LV_USE_FREETYPE                 0
#define LV_USE_TINY_TTF                 0
#define LV_USE_RLOTTIE                  0
#define LV_USE_VECTOR_GRAPHIC           0
#define LV_USE_THORVG_INTERNAL          0
#define LV_USE_THORVG_EXTERNAL          0
#define LV_USE_LZ4_INTERNAL             0
#define LV_USE_LZ4_EXTERNAL             0
#define LV_USE_FFMPEG                   0

/*====================
 * OTHERS & DRIVERS
 *====================*/
#define LV_USE_SNAPSHOT                 0
#define LV_USE_MONKEY                   0
#define LV_USE_GRIDNAV                  0
#define LV_USE_FRAGMENT                 0
#define LV_USE_IMGFONT                  0
#define LV_USE_IME_PINYIN               0
#define LV_USE_FILE_EXPLORER            0

/* Disable all built-in Linux/PC drivers; we use our own direct DRM/evdev HAL */
#define LV_USE_SDL                      0
#define LV_USE_X11                      0
#define LV_USE_WAYLAND                  0
#define LV_USE_LINUX_FBDEV              0
#define LV_USE_LINUX_DRM                0
#define LV_USE_NUTTX                    0
#define LV_USE_TFT_ESPI                 0
#define LV_USE_EVDEV                    0
#define LV_USE_LIBINPUT                 0
#define LV_USE_ST7735                   0
#define LV_USE_ST7789                   0
#define LV_USE_ST7796                   0
#define LV_USE_ILI9341                  0
#define LV_USE_RENESAS_GLCDC            0
#define LV_USE_WINDOWS                  0
#define LV_USE_OPENGLES                 0
#define LV_USE_QNX                      0

#define LV_BUILD_EXAMPLES               0

#endif /* LV_CONF_H */
