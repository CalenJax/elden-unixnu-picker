/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Purpose-built 8.8-inch 3040x1904 (408 DPI) FreeType 2 LVGL UI for Lenovo Legion Y700 Gen 4 (TB322FC / elden).
 *
 * Improvements over generic 13.2" upstream layout:
 *  - Real FreeType 2 hinted CFF/TTF rendering (regular + synthetic bold weights, 2048-glyph cache)
 *  - Calibrated 8.8" typography & flex auto-layout cards (zero clipping on fresh & installed screens)
 *  - Persistent top bar with live Wi-Fi/battery status, 1-tap 180 deg screen flip, EN/中文, Reboot, Poweroff
 *  - Zero dead ends: Back button on Wi-Fi/Layouts/Account/Confirm, direct Wi-Fi setup from Welcome,
 *    non-blocking async Wi-Fi scan/connect indicators, and green Route-1 Locked-BL + Firmware badges.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ui.h"

#define W 3040
#define H 1904
#define M 110
#define TOP_H 124

/* Modern high-contrast OLED dark slate palette */
#define C_BG        0x0B0D12
#define C_CARD      0x141821
#define C_CARD_ALT  0x1A202C
#define C_SEL       0x1E293B
#define C_BDR       0x262E3D
#define C_BDR_HI    0x3B82F6
#define C_ACCENT    0x2F81F7
#define C_ACCENT_PR 0x1D6CE0
#define C_WELL      0x10141C
#define C_FG        0xF4F6FA
#define C_MUTED     0x94A3B8
#define C_DIM       0x64748B
#define C_GREEN     0x22C55E
#define C_AMBER     0xF59E0B
#define C_RED       0xEF4444
#define C_BTN_PR    0x283244

#define REPO_URL "github.com/chenyuhao0628/legion-y700-gen4-macos"

enum {
    F_SM, F_BODY, F_MD, F_MD_B, F_LG_B, F_TITLE_B, F_HERO_B, F_BIG_B, F_COUNT
};
static const int FONT_PX[F_COUNT] = { 32, 38, 44, 44, 54, 72, 92, 210 };
static const lv_freetype_font_style_t FONT_STY[F_COUNT] = {
    LV_FREETYPE_FONT_STYLE_NORMAL,
    LV_FREETYPE_FONT_STYLE_NORMAL,
    LV_FREETYPE_FONT_STYLE_NORMAL,
    LV_FREETYPE_FONT_STYLE_BOLD,
    LV_FREETYPE_FONT_STYLE_BOLD,
    LV_FREETYPE_FONT_STYLE_BOLD,
    LV_FREETYPE_FONT_STYLE_BOLD,
    LV_FREETYPE_FONT_STYLE_BOLD,
};
static lv_font_t *font[F_COUNT];

enum {
    S_HEADER, S_FOOTER, S_ROTATE, S_LANG_BTN, S_REBOOT_BTN, S_POWEROFF_BTN,
    S_OFFLINE, S_WIFI_CONNECTED,
    S_HERO_FRESH, S_HERO_MAINTAIN, S_SUB_FRESH, S_SUB_MAINTAIN,
    S_BTN_START, S_BTN_WIFI, S_BTN_WIFI_OK,
    S_DEV_TITLE, S_MODEL, S_HARDWARE, S_SYSTEMS, S_FIRMWARE, S_BATTERY, S_BOOT_MODE,
    S_PRODUCT_VAL, S_NONE, S_CHARGING, S_FW_OK, S_FW_MISSING, S_BL_GREEN, S_BL_UNLOCKED,
    S_LAYOUT_TITLE, S_LAYOUT_SUB, S_LAYOUT_SAFE_TITLE, S_LAYOUT_SAFE_BODY, S_REGION, S_BACK, S_CONTINUE, S_SKIP_CONT, S_WIFI_DONE,
    S_ACCOUNT_TITLE, S_ACCOUNT_SUB, S_DEFAULT_ACCT, S_USER, S_PASSWORD, S_REPEAT,
    S_BAD_USER, S_RESERVED, S_BAD_PASSWORD,
    S_WIFI_TITLE, S_WIFI_NEED, S_SCAN, S_SCANNING, S_NO_NETS, S_OPEN, S_NETWORK,
    S_PICK_NET, S_SHOW, S_HIDE, S_PROXY, S_PROXY_HINT, S_CONNECT, S_CONNECTING,
    S_WIFI_READY, S_ERR_AUTH, S_ERR_DHCP, S_ERR_DNS, S_ERR_PROXY, S_ERR_TIMEOUT,
    S_CONFIRM_TITLE, S_ERASE, S_KEEP, S_SIZES, S_MINUTES, S_HOLD, S_STARTING,
    S_INSTALLING, S_UPDATING, S_ETA_MIN, S_ETA_LESS, S_CHARGER,
    S_DONE, S_REBOOT_NOW, S_REBOOT_IN, S_ERR_TITLE, S_ERR_STEP, S_RETRY, S_COUNT
};

static const char *const STR[S_COUNT][2] = {
    [S_HEADER]        = { "联想拯救者 Y700 四代 · macOS 安装器", "Legion Y700 Gen 4 · macOS Installer" },
    [S_FOOTER]        = { "TB322FC (elden) 零专有固件板端环境 · " REPO_URL, "TB322FC (elden) Zero-FW On-Device Installer · " REPO_URL },
    [S_ROTATE]        = { "旋转 180°", "Flip 180°" },
    [S_LANG_BTN]      = { "EN", "中文" },
    [S_REBOOT_BTN]    = { "重启", "Reboot" },
    [S_POWEROFF_BTN]  = { "关机", "Power Off" },
    [S_OFFLINE]       = { "未连 Wi-Fi", "Offline" },
    [S_WIFI_CONNECTED]= { "Wi-Fi: %s", "Wi-Fi: %s" },
    [S_HERO_FRESH]    = { "安装 macOS", "Install macOS" },
    [S_HERO_MAINTAIN] = { "管理与更新 macOS", "Manage macOS" },
    [S_SUB_FRESH]     = { "macOS %s · 版本 %s · 全程保护原厂 sda1..sda15", "macOS %s · %s · Stock sda1..sda15 protected" },
    [S_SUB_MAINTAIN]  = { "已检测到本机 macOS · 目标 macOS %s (%s)", "Existing macOS detected · Target macOS %s (%s)" },
    [S_BTN_START]     = { "开始安装 macOS", "Install macOS" },
    [S_BTN_WIFI]      = { "Wi-Fi 网络设置", "Wi-Fi Setup" },
    [S_BTN_WIFI_OK]   = { "Wi-Fi 已连接 (%s)", "Wi-Fi Connected (%s)" },
    [S_DEV_TITLE]     = { "本机硬件与环境自检", "Device Diagnostics" },
    [S_MODEL]         = { "机型", "Model" },
    [S_HARDWARE]      = { "内存与存储", "Memory & Storage" },
    [S_SYSTEMS]       = { "现有系统", "Systems" },
    [S_FIRMWARE]      = { "原厂固件", "Stock Firmware" },
    [S_BATTERY]       = { "电池状态", "Battery" },
    [S_BOOT_MODE]     = { "引导模式", "Boot Mode" },
    [S_PRODUCT_VAL]   = { "拯救者 Y700 四代 · %s", "Legion Y700 Gen 4 · %s" },
    [S_NONE]          = { "无", "None" },
    [S_CHARGING]      = { "充电中", "Charging" },
    [S_FW_OK]         = { "已只读提取 %d/14", "RO Extracted %d/14" },
    [S_FW_MISSING]    = { "未提取 (%d/14)", "Incomplete (%d/14)" },
    [S_BL_GREEN]      = { "未解锁 · 绿锁兼容", "Locked · Green Boot OK" },
    [S_BL_UNLOCKED]   = { "已解锁 · Fastboot", "Unlocked · Fastboot" },
    [S_LAYOUT_TITLE]  = { "选择分区方案", "Choose Storage Layout" },
    [S_LAYOUT_SUB]    = { "只读保护原厂 sda1..sda15 分区，不会破坏 Android 系统与原厂固件", "Stock sda1..sda15 stay strictly read-only; Android system stays intact" },
    [S_LAYOUT_SAFE_TITLE] = { "安全边界与分区说明", "Safety Boundary & Partition Plan" },
    [S_LAYOUT_SAFE_BODY]  = { "• 原厂 LUN0 关键分区 sda1..sda15（含 Modem/XBL/原厂固件）全程保持只读保护\n• 仅在 userdata 尾部无损切分 macos_esp (1 GiB)、macos_nvram (64 MiB) 与 macos (APFS)\n• 随时可通过 9008 在 6 秒内恢复原厂 Android boot_a，不影响原厂系统", "• Protected LUN0 partitions sda1..sda15 remain strictly read-only at all times\n• Carves macos_esp (1 GiB), macos_nvram (64 MiB), and macos (APFS) from tail of userdata\n• Stock Android boot_a can be restored in ~6 s via EDL 9008 at any time" },
    [S_REGION]        = { "macOS 系统语言与地区", "macOS Language & Region" },
    [S_BACK]          = { "返回", "Back" },
    [S_CONTINUE]      = { "继续", "Continue" },
    [S_SKIP_CONT]     = { "已联网 · 继续", "Online · Continue" },
    [S_WIFI_DONE]     = { "完成 · 返回主页", "Done · Back" },
    [S_ACCOUNT_TITLE] = { "macOS 管理员账户", "macOS Administrator" },
    [S_ACCOUNT_SUB]   = { "也可直接使用公开默认账户 erhai / yzddmr6，进入桌面后再修改密码。", "Or use the default account erhai / yzddmr6 and change it after login." },
    [S_DEFAULT_ACCT]  = { "使用默认账户 (erhai)", "Use Default (erhai)" },
    [S_USER]          = { "用户名（小写字母开头）", "Username (lowercase)" },
    [S_PASSWORD]      = { "密码", "Password" },
    [S_REPEAT]        = { "确认密码", "Confirm password" },
    [S_BAD_USER]      = { "用户名须以小写字母开头，仅含字母/数字/下划线。", "Use lowercase letters, digits, _ or -." },
    [S_RESERVED]      = { "该用户名被系统保留，请换一个。", "This username is reserved." },
    [S_BAD_PASSWORD]  = { "两次输入的密码不一致或为空。", "Passwords do not match or are empty." },
    [S_WIFI_TITLE]    = { "连接 Wi-Fi", "Connect to Wi-Fi" },
    [S_WIFI_NEED]     = { "下载组件约需 %.1f GiB，建议连接 5 GHz 网络。", "Downloads ~%.1f GiB; 5 GHz Wi-Fi recommended." },
    [S_SCAN]          = { "刷新", "Scan" },
    [S_SCANNING]      = { "正在扫描周围 Wi-Fi 网络…", "Scanning nearby Wi-Fi networks…" },
    [S_NO_NETS]       = { "未发现 Wi-Fi 热点，请点「刷新」重试", "No networks found — tap Scan to retry" },
    [S_OPEN]          = { "开放", "Open" },
    [S_NETWORK]       = { "目标网络", "Selected Network" },
    [S_PICK_NET]      = { "请在左侧点选 Wi-Fi 名称", "Select a network on the left" },
    [S_SHOW]          = { "显示", "Show" },
    [S_HIDE]          = { "隐藏", "Hide" },
    [S_PROXY]         = { "HTTP 代理（可选）", "HTTP Proxy (Optional)" },
    [S_PROXY_HINT]    = { "例如 10.0.0.10:7890", "e.g. 10.0.0.10:7890" },
    [S_CONNECT]       = { "连接", "Connect" },
    [S_CONNECTING]    = { "正在连接 %s…", "Connecting to %s…" },
    [S_WIFI_READY]    = { "已连接 %s（%s）", "Connected to %s (%s)" },
    [S_ERR_AUTH]      = { "Wi-Fi 密码错误或认证被拒。", "Wrong password or authentication failed." },
    [S_ERR_DHCP]      = { "已关联热点，但获取 IP 地址超时。", "Associated, but DHCP timed out." },
    [S_ERR_DNS]       = { "已拿到 IP，但无法解析网络域名。", "Got IP, but DNS resolution failed." },
    [S_ERR_PROXY]     = { "代理格式无效，请填 主机:端口。", "Invalid proxy format (host:port)." },
    [S_ERR_TIMEOUT]   = { "连接超时，请检查信号后重试。", "Connection timed out." },
    [S_CONFIRM_TITLE] = { "确认开始操作", "Confirm Operation" },
    [S_ERASE]         = { "将覆盖 / 写入", "Will Modify" },
    [S_KEEP]          = { "将严格保留", "Will Preserve" },
    [S_SIZES]         = { "分区分配：%s", "Allocation: %s" },
    [S_MINUTES]       = { "预计耗时约 %d 分钟", "Estimated time: ~%d min" },
    [S_HOLD]          = { "按住 2 秒开始", "Hold 2 s to Start" },
    [S_STARTING]      = { "正在启动…", "Starting…" },
    [S_INSTALLING]    = { "正在安装 macOS", "Installing macOS" },
    [S_UPDATING]      = { "正在更新 macOS", "Updating macOS" },
    [S_ETA_MIN]       = { "预计剩余约 %d 分钟", "About %d min remaining" },
    [S_ETA_LESS]      = { "预计剩余不到 1 分钟", "Less than 1 min remaining" },
    [S_CHARGER]       = { "请保持电源连接，完成前请勿强制断电。", "Keep charger connected and do not force power off." },
    [S_DONE]          = { "操作已完成", "Completed" },
    [S_REBOOT_NOW]    = { "立即重启", "Reboot Now" },
    [S_REBOOT_IN]     = { "%d 秒后自动重启", "Rebooting in %d s" },
    [S_ERR_TITLE]     = { "未能完成当前操作", "Operation Did Not Finish" },
    [S_ERR_STEP]      = { "阶段：%s", "Step: %s" },
    [S_RETRY]         = { "返回上一步", "Go Back" },
};

struct name_entry { const char *id, *zh, *en; };
static const struct name_entry SYSTEM_NAMES[] = {
    { "android", "Android", "Android" },
    { "macos", "macOS", "macOS" },
    { "linux", "Linux", "Linux" },
    { NULL, NULL, NULL },
};
static const struct name_entry DATA_NAMES[] = {
    { "android_system", "原厂 sda1..sda15 与 Android 系统", "Stock sda1..sda15 & Android OS" },
    { "android_data", "Android 用户数据", "Android user data" },
    { "macos_data", "macOS 现有系统与用户数据", "Existing macOS data" },
    { "macos_boot", "macOS 引导分区 (macos_esp) 与 boot_a", "macOS ESP & signed boot_a" },
    { NULL, NULL, NULL },
};
static const struct name_entry STEP_NAMES[] = {
    { "check", "环境与电源自检", "Preflight check" },
    { "partition", "安全分区 (保护 sda1..sda15)", "Partition storage" },
    { "download", "下载并校验构建产物", "Download & verify" },
    { "assemble", "本地组装 APFS 与 BOOT.BIN", "Assemble APFS & BOOT.BIN" },
    { "boot", "绿锁签包并写入 boot_a", "Sign & write boot_a" },
    { NULL, NULL, NULL },
};
static const struct name_entry MODE_TITLES[] = {
    { "update", "更新 macOS 引导与内核", "Update macOS Boot & Kernel" },
    { "reinstall-macos", "重装 macOS 系统", "Reinstall macOS" },
    { "install", "全新安装 / 调整分区", "Clean Install / Partition" },
    { NULL, NULL, NULL },
};
static const struct name_entry MODE_NOTES[] = {
    { "update", "保留全部个人数据，仅更新预构建内核、驱动与 BOOT.BIN", "Keeps all data; updates kernel, drivers & BOOT.BIN" },
    { "reinstall-macos", "重建 macOS 系统盘，原厂 Android 分区与数据保持不动", "Rebuilds macOS disk; Android stays untouched" },
    { "install", "重新选择 Android / macOS 空间分配（严格保护 sda1..sda15）", "Choose Android / macOS split (sda1..sda15 protected)" },
    { NULL, NULL, NULL },
};
static const struct name_entry REGION_NAMES[] = {
    { "zh_CN", "简体中文", NULL },
    { "zh_TW", "繁體中文", NULL },
    { "en_US", "English (US)", NULL },
    { "en_GB", "English (UK)", NULL },
    { "ja_JP", "日本語", NULL },
    { "ko_KR", "한국어", NULL },
    { NULL, NULL, NULL },
};

static int lang;
#define T(s) STR[s][lang]

static lv_obj_t *root;
static cJSON *cur;
static char cur_screen[32];
static char sel_layout[64] = "android-macos";
static char sel_region[16] = "zh_CN";
#define FIELD_MAX 128
static char sel_ssid[128], tried_ssid[128], psk[FIELD_MAX], proxy[FIELD_MAX];
static int psk_shown, kb_mode, typing_proxy;
static lv_obj_t *ta, *proxy_ta, *kb, *focused_field;
static lv_obj_t *username_ta, *password_ta, *repeat_ta;
static int countdown;
static lv_timer_t *done_timer;
static uint32_t hold_start;
static int hold_fired;
static lv_obj_t *hold_fill, *hold_label;
static lv_obj_t *pg_pct, *pg_eta, *pg_bar, *pg_steps;

static const char *jstr(const cJSON *o, const char *k)
{
    const cJSON *v = o ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL;
    return cJSON_IsString(v) ? v->valuestring : NULL;
}

static double jnum(const cJSON *o, const char *k, double def)
{
    const cJSON *v = o ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL;
    return cJSON_IsNumber(v) ? v->valuedouble : def;
}

static int jbool(const cJSON *o, const char *k)
{
    const cJSON *v = o ? cJSON_GetObjectItemCaseSensitive(o, k) : NULL;
    return cJSON_IsTrue(v);
}

static const char *name_of(const struct name_entry *t, const char *id)
{
    if (!id)
        return "";
    for (; t->id; t++)
        if (!strcmp(t->id, id))
            return (lang && t->en) ? t->en : t->zh;
    return id;
}

static void send_action(const char *act, const char *k1, const char *v1, const char *k2, const char *v2)
{
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "action", act);
    if (k1) cJSON_AddStringToObject(m, k1, v1 ? v1 : "");
    if (k2) cJSON_AddStringToObject(m, k2, v2 ? v2 : "");
    ui_send(m);
}

static void redraw(void);

static lv_obj_t *bare(lv_obj_t *p)
{
    lv_obj_t *o = lv_obj_create(p);
    lv_obj_remove_style_all(o);
    lv_obj_set_scrollbar_mode(o, LV_SCROLLBAR_MODE_OFF);
    lv_obj_set_scrollable(o, false);
    return o;
}

static lv_obj_t *box(lv_obj_t *p, int x, int y, int w, int h, int bg, int border, int bw, int radius)
{
    lv_obj_t *o = bare(p);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    if (bg >= 0) {
        lv_obj_set_style_bg_color(o, lv_color_hex((uint32_t)bg), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }
    if (border >= 0) {
        lv_obj_set_style_border_color(o, lv_color_hex((uint32_t)border), 0);
        lv_obj_set_style_border_width(o, bw, 0);
    }
    lv_obj_set_style_radius(o, radius, 0);
    return o;
}

static lv_obj_t *stack(lv_obj_t *p, lv_flex_flow_t flow, int gap)
{
    lv_obj_t *o = bare(p);
    lv_obj_set_size(o, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(o, flow);
    lv_obj_set_flex_align(o, LV_FLEX_ALIGN_START,
                          flow == LV_FLEX_FLOW_ROW ? LV_FLEX_ALIGN_CENTER : LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_style_pad_row(o, gap, 0);
    lv_obj_set_style_pad_column(o, gap, 0);
    return o;
}

static lv_obj_t *text(lv_obj_t *p, const char *s, int f, uint32_t color, int width)
{
    lv_obj_t *l = lv_label_create(p);
    lv_label_set_text(l, s ? s : "");
    lv_obj_set_style_text_font(l, font[f], 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    if (width > 0) {
        lv_obj_set_width(l, width);
        lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
    }
    return l;
}

static lv_obj_t *button(lv_obj_t *p, int w, int h, const char *s, int style_kind, lv_event_cb_t cb, void *ud)
{
    /* style_kind: 0=secondary, 1=primary blue, 2=green success, 3=compact topbar pill */
    uint32_t bg = style_kind == 1 ? C_ACCENT : style_kind == 2 ? C_GREEN : C_CARD_ALT;
    uint32_t pr = style_kind == 1 ? C_ACCENT_PR : style_kind == 2 ? 0x16A34A : C_BTN_PR;
    int bdr = (style_kind == 1 || style_kind == 2) ? -1 : C_BDR;
    int rad = style_kind == 3 ? 18 : 22;
    int fnt = style_kind == 3 ? F_SM : F_MD_B;
    uint32_t fg = (style_kind == 2) ? 0x052E16 : C_FG;

    lv_obj_t *b = box(p, 0, 0, w, h, (int)bg, bdr, 2, rad);
    lv_obj_set_clickable(b, true);
    lv_obj_set_style_bg_color(b, lv_color_hex(pr), LV_STATE_PRESSED);
    if (w == LV_SIZE_CONTENT)
        lv_obj_set_style_pad_hor(b, style_kind == 3 ? 28 : 40, 0);
    lv_obj_t *l = text(b, s, fnt, fg, 0);
    lv_obj_center(l);
    if (cb)
        lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, ud);
    return b;
}

static void hline(lv_obj_t *p, int w)
{
    box(p, 0, 0, w, 1, C_BDR, -1, 0, 0);
}

static void on_action(lv_event_t *e) { send_action(lv_event_get_user_data(e), NULL, NULL, NULL, NULL); }
static void on_mode(lv_event_t *e)   { send_action("mode", "value", lv_event_get_user_data(e), NULL, NULL); }
static void on_lang(lv_event_t *e)   { (void)e; lang ^= 1; send_action("lang", "value", lang ? "en" : "zh", NULL, NULL); redraw(); }
static void on_rotate(lv_event_t *e) { (void)e; ui_flip_180(); }

/* Persistent header bar + footer with live status, 180-deg flip, language, reboot & poweroff */
static void draw_frame(const cJSON *m)
{
    lv_obj_t *hdr = box(root, 0, 0, W, TOP_H, 0x0E1118, -1, 0, 0);
    box(root, 0, TOP_H, W, 2, C_BDR, -1, 0, 0);

    lv_obj_t *lrow = stack(hdr, LV_FLEX_FLOW_ROW, 28);
    lv_obj_align(lrow, LV_ALIGN_LEFT_MID, M, 0);
    text(lrow, T(S_HEADER), F_MD_B, C_FG, 0);

    /* Compact live Wi-Fi & Battery status pill in top bar */
    const cJSON *st = m ? cJSON_GetObjectItemCaseSensitive(m, "status") : NULL;
    if (cJSON_IsObject(st)) {
        char pill_txt[160];
        const char *wssid = jstr(st, "wifi_ssid");
        int batt = (int)jnum(st, "battery", -1);
        int chg = jbool(st, "charging");
        const char *chg_txt = chg ? (lang ? " CHG" : " 充电中") : "";
        if (wssid && *wssid) {
            if (batt >= 0)
                snprintf(pill_txt, sizeof pill_txt, "Wi-Fi: %.18s  ·  %d%%%s", wssid, batt, chg_txt);
            else
                snprintf(pill_txt, sizeof pill_txt, "Wi-Fi: %.18s", wssid);
        } else if (batt >= 0) {
            snprintf(pill_txt, sizeof pill_txt, "%s  ·  %d%%%s", T(S_OFFLINE), batt, chg_txt);
        } else {
            snprintf(pill_txt, sizeof pill_txt, "%s", T(S_OFFLINE));
        }
        lv_obj_t *pill = box(lrow, 0, 0, LV_SIZE_CONTENT, 58, C_CARD_ALT, (wssid && *wssid) ? C_GREEN : C_BDR, 2, 29);
        lv_obj_set_style_pad_hor(pill, 24, 0);
        lv_obj_center(text(pill, pill_txt, F_SM, (wssid && *wssid) ? C_GREEN : C_MUTED, 0));
    }

    int busy = (m && jstr(m, "screen") && !strcmp(jstr(m, "screen"), "progress"));
    lv_obj_t *rrow = stack(hdr, LV_FLEX_FLOW_ROW, 18);
    lv_obj_align(rrow, LV_ALIGN_RIGHT_MID, -M, 0);
    button(rrow, LV_SIZE_CONTENT, 68, T(S_ROTATE), 3, on_rotate, NULL);
    button(rrow, LV_SIZE_CONTENT, 68, T(S_LANG_BTN), 3, on_lang, NULL);
    if (!busy) {
        button(rrow, LV_SIZE_CONTENT, 68, T(S_REBOOT_BTN), 3, on_action, "reboot");
        button(rrow, LV_SIZE_CONTENT, 68, T(S_POWEROFF_BTN), 3, on_action, "poweroff");
    }

    lv_obj_t *ft = text(root, T(S_FOOTER), F_SM, C_DIM, 0);
    lv_obj_align(ft, LV_ALIGN_BOTTOM_MID, 0, -28);
}

/* ---- Screen 1: Welcome ---- */

static void device_row(lv_obj_t *card, const char *label, const char *value, uint32_t color)
{
    lv_obj_t *row = box(card, 0, 0, 1100, 96, -1, -1, 0, 0);
    lv_obj_t *l = text(row, label, F_BODY, C_MUTED, 0);
    lv_obj_align(l, LV_ALIGN_LEFT_MID, 0, 0);
    lv_obj_t *v = text(row, value, F_MD_B, color, 0);
    lv_obj_align(v, LV_ALIGN_RIGHT_MID, 0, 0);
}

static void systems_str(const cJSON *arr, char *buf, size_t n)
{
    buf[0] = 0;
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        if (!cJSON_IsString(it)) continue;
        size_t len = strlen(buf);
        snprintf(buf + len, n - len, "%s%s", len ? " · " : "", name_of(SYSTEM_NAMES, it->valuestring));
    }
    if (!buf[0]) snprintf(buf, n, "%s", T(S_NONE));
}

static void build_welcome(const cJSON *m)
{
    char a[256], b[256];
    const cJSON *dev = cJSON_GetObjectItemCaseSensitive(m, "device");
    const cJSON *installed = cJSON_GetObjectItemCaseSensitive(m, "installed");
    const cJSON *modes = cJSON_GetObjectItemCaseSensitive(m, "modes");
    const cJSON *st = cJSON_GetObjectItemCaseSensitive(m, "status");
    const char *ver = jstr(m, "version") ? jstr(m, "version") : "v0.17.0";
    const char *macos = jstr(m, "macos") ? jstr(m, "macos") : "27.3 (26C62)";
    const char *wssid = st ? jstr(st, "wifi_ssid") : NULL;

    lv_obj_t *left = stack(root, LV_FLEX_FLOW_COLUMN, 22);
    lv_obj_set_width(left, 1520);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, M, 20);

    if (!cJSON_IsObject(installed)) {
        text(left, T(S_HERO_FRESH), F_HERO_B, C_FG, 1500);
        snprintf(a, sizeof a, T(S_SUB_FRESH), macos, ver);
        text(left, a, F_BODY, C_MUTED, 1500);
        box(left, 0, 0, 1, 36, -1, -1, 0, 0);
        lv_obj_t *row = stack(left, LV_FLEX_FLOW_ROW, 28);
        button(row, 520, 132, T(S_BTN_START), 1, on_mode, "install");
        if (wssid && *wssid) {
            snprintf(a, sizeof a, T(S_BTN_WIFI_OK), wssid);
            button(row, LV_SIZE_CONTENT, 132, a, 2, on_action, "open_wifi");
        } else {
            button(row, 440, 132, T(S_BTN_WIFI), 0, on_action, "open_wifi");
        }
    } else {
        text(left, T(S_HERO_MAINTAIN), F_HERO_B, C_FG, 1500);
        snprintf(a, sizeof a, T(S_SUB_MAINTAIN), macos, ver);
        text(left, a, F_BODY, C_MUTED, 1500);
        box(left, 0, 0, 1, 12, -1, -1, 0, 0);
        const cJSON *it;
        int idx = 0;
        cJSON_ArrayForEach(it, modes) {
            if (!cJSON_IsString(it)) continue;
            int is_first = (idx++ == 0);
            lv_obj_t *card = box(left, 0, 0, 1480, LV_SIZE_CONTENT, C_CARD, is_first ? C_BDR_HI : C_BDR, is_first ? 3 : 2, 24);
            lv_obj_set_style_pad_hor(card, 40, 0);
            lv_obj_set_style_pad_ver(card, 26, 0);
            lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
            lv_obj_set_style_pad_row(card, 10, 0);
            lv_obj_set_clickable(card, true);
            lv_obj_set_style_bg_color(card, lv_color_hex(C_SEL), LV_STATE_PRESSED);
            lv_obj_add_event_cb(card, on_mode, LV_EVENT_CLICKED, it->valuestring);
            text(card, name_of(MODE_TITLES, it->valuestring), F_LG_B, C_FG, 1400);
            text(card, name_of(MODE_NOTES, it->valuestring), F_BODY, C_MUTED, 1400);
        }
        box(left, 0, 0, 1, 8, -1, -1, 0, 0);
        if (wssid && *wssid) {
            snprintf(a, sizeof a, T(S_BTN_WIFI_OK), wssid);
            button(left, LV_SIZE_CONTENT, 104, a, 2, on_action, "open_wifi");
        } else {
            button(left, 440, 104, T(S_BTN_WIFI), 0, on_action, "open_wifi");
        }
    }

    /* Right-hand live hardware telemetry card */
    lv_obj_t *card = box(root, 0, 0, 1180, LV_SIZE_CONTENT, C_CARD, C_BDR, 2, 28);
    lv_obj_set_style_pad_all(card, 40, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 0, 0);
    lv_obj_align(card, LV_ALIGN_RIGHT_MID, -M, 20);

    lv_obj_t *dt = text(card, T(S_DEV_TITLE), F_SM, C_MUTED, 0);
    lv_obj_set_style_pad_bottom(dt, 18, 0);

    snprintf(a, sizeof a, T(S_PRODUCT_VAL), jstr(dev, "model") ? jstr(dev, "model") : "TB322FC");
    device_row(card, T(S_MODEL), a, C_FG);
    hline(card, 1100);

    snprintf(a, sizeof a, "%d GB · %d GB", (int)jnum(dev, "ram_gb", 16), (int)jnum(dev, "disk_gb", 512));
    device_row(card, T(S_HARDWARE), a, C_FG);
    hline(card, 1100);

    systems_str(cJSON_GetObjectItemCaseSensitive(dev, "systems"), b, sizeof b);
    device_row(card, T(S_SYSTEMS), b, C_FG);
    hline(card, 1100);

    int fw_ok = jbool(dev, "fw_ok");
    int fw_cnt = (int)jnum(dev, "fw_count", 0);
    snprintf(a, sizeof a, T(fw_ok ? S_FW_OK : S_FW_MISSING), fw_cnt);
    device_row(card, T(S_FIRMWARE), a, fw_ok ? C_GREEN : C_AMBER);
    hline(card, 1100);

    int chg = jbool(dev, "charging");
    int bat = (int)jnum(dev, "battery", 0);
    if (chg) snprintf(a, sizeof a, "%d%% · %s", bat, T(S_CHARGING));
    else snprintf(a, sizeof a, "%d%%", bat);
    device_row(card, T(S_BATTERY), a, (bat >= 50 || chg) ? C_FG : C_AMBER);
    hline(card, 1100);

    int unlocked = jbool(dev, "unlocked");
    device_row(card, T(S_BOOT_MODE), T(unlocked ? S_BL_UNLOCKED : S_BL_GREEN), C_GREEN);
}

/* ---- Screen 2: Layouts ---- */

static void on_layout(lv_event_t *e) { snprintf(sel_layout, sizeof sel_layout, "%s", (const char *)lv_event_get_user_data(e)); redraw(); }
static void on_region(lv_event_t *e) { snprintf(sel_region, sizeof sel_region, "%s", (const char *)lv_event_get_user_data(e)); redraw(); }
static void on_layout_go(lv_event_t *e) { (void)e; send_action("layout", "id", sel_layout, "region", sel_region); }

static void build_layouts(const cJSON *m)
{
    char a[256];
    lv_obj_t *t = text(root, T(S_LAYOUT_TITLE), F_TITLE_B, C_FG, 0);
    lv_obj_set_pos(t, M, 168);
    lv_obj_t *sub = text(root, T(S_LAYOUT_SUB), F_BODY, C_MUTED, W - 2 * M);
    lv_obj_set_pos(sub, M, 262);

    int i = 0;
    const cJSON *opt;
    cJSON_ArrayForEach(opt, cJSON_GetObjectItemCaseSensitive(m, "options")) {
        const char *id = jstr(opt, "id");
        if (!id || i >= 2) continue;
        int sel = !strcmp(id, sel_layout);
        int cw = 1380, ch = 410;
        lv_obj_t *card = box(root, M + i * (cw + 60), 356, cw, ch, sel ? C_SEL : C_CARD, sel ? C_BDR_HI : C_BDR, sel ? 4 : 2, 28);
        lv_obj_set_clickable(card, true);
        lv_obj_add_event_cb(card, on_layout, LV_EVENT_CLICKED, (void *)id);

        const char *title_txt = !strcmp(id, "android-macos")
            ? (lang ? "Android + macOS (Recommended)" : "Android + macOS 双系统（推荐）")
            : (lang ? "macOS Large Space" : "macOS 大空间方案");
        lv_obj_t *l = text(card, title_txt, F_LG_B, C_FG, cw - 96);
        lv_obj_set_pos(l, 48, 44);

        const cJSON *parts = cJSON_GetObjectItemCaseSensitive(opt, "parts"), *p;
        double total = 0;
        a[0] = 0;
        cJSON_ArrayForEach(p, parts) {
            const cJSON *pid = cJSON_GetArrayItem(p, 0), *v = cJSON_GetArrayItem(p, 1);
            double gb = cJSON_IsNumber(v) ? v->valuedouble : 0;
            total += gb;
            size_t len = strlen(a);
            snprintf(a + len, sizeof a - len, "%s%s %d GB", len ? "   ·   " : "",
                     name_of(SYSTEM_NAMES, cJSON_IsString(pid) ? pid->valuestring : "?"), (int)gb);
        }
        l = text(card, a, F_MD, C_MUTED, cw - 96);
        lv_obj_set_pos(l, 48, 134);

        int bw = cw - 96, x = 0, n = cJSON_GetArraySize(parts), k = 0;
        lv_obj_t *bar = box(card, 48, ch - 110, bw, 52, C_WELL, -1, 0, 26);
        lv_obj_set_style_clip_corner(bar, true, 0);
        cJSON_ArrayForEach(p, parts) {
            const cJSON *pid = cJSON_GetArrayItem(p, 0), *v = cJSON_GetArrayItem(p, 1);
            int w = (++k == n || total <= 0) ? bw - x : (int)(bw * (cJSON_IsNumber(v) ? v->valuedouble : 0) / total);
            uint32_t col = (cJSON_IsString(pid) && !strcmp(pid->valuestring, "macos")) ? C_ACCENT : 0x64748B;
            if (w > 6) box(bar, x, 0, w - (k == n ? 0 : 6), 52, (int)col, -1, 0, 0);
            x += w;
        }
        i++;
    }

    lv_obj_t *rl = text(root, T(S_REGION), F_MD_B, C_MUTED, 0);
    lv_obj_set_pos(rl, M, 860);
    lv_obj_t *rrow = stack(root, LV_FLEX_FLOW_ROW, 24);
    lv_obj_set_pos(rrow, M, 934);
    const cJSON *r;
    cJSON_ArrayForEach(r, cJSON_GetObjectItemCaseSensitive(m, "regions")) {
        if (!cJSON_IsString(r)) continue;
        int sel = !strcmp(r->valuestring, sel_region);
        lv_obj_t *chip = box(rrow, 0, 0, LV_SIZE_CONTENT, 100, sel ? C_SEL : C_CARD, sel ? C_BDR_HI : C_BDR, sel ? 3 : 2, 50);
        lv_obj_set_style_pad_hor(chip, 44, 0);
        lv_obj_set_clickable(chip, true);
        lv_obj_add_event_cb(chip, on_region, LV_EVENT_CLICKED, r->valuestring);
        lv_obj_center(text(chip, name_of(REGION_NAMES, r->valuestring), F_BODY, sel ? C_FG : C_MUTED, 0));
    }

    lv_obj_t *safe = box(root, M, 1110, W - 2 * M, LV_SIZE_CONTENT, C_CARD, C_BDR, 2, 26);
    lv_obj_set_style_pad_hor(safe, 48, 0);
    lv_obj_set_style_pad_ver(safe, 34, 0);
    lv_obj_set_flex_flow(safe, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(safe, 14, 0);
    text(safe, T(S_LAYOUT_SAFE_TITLE), F_MD_B, C_GREEN, W - 2 * M - 96);
    text(safe, T(S_LAYOUT_SAFE_BODY), F_BODY, C_MUTED, W - 2 * M - 96);

    lv_obj_t *bk = button(root, 360, 124, T(S_BACK), 0, on_action, "back");
    lv_obj_set_pos(bk, M, 1610);
    lv_obj_t *go = button(root, 520, 124, T(S_CONTINUE), 1, on_layout_go, NULL);
    lv_obj_set_pos(go, W - M - 520, 1610);
}

/* ---- Keyboard & Inputs ---- */

#define KB_LOWER 0
#define KB_UPPER 1
#define KB_SYMBOL 2
#define WD(n) ((lv_buttonmatrix_ctrl_t)(n))

static const char *const KB_MAP[3][50] = {
    { "1","2","3","4","5","6","7","8","9","0","\n",
      "q","w","e","r","t","y","u","i","o","p","\n",
      "a","s","d","f","g","h","j","k","l","\n",
      "⇧","z","x","c","v","b","n","m","←","\n",
      "#+="," ",".","-","_","" },
    { "1","2","3","4","5","6","7","8","9","0","\n",
      "Q","W","E","R","T","Y","U","I","O","P","\n",
      "A","S","D","F","G","H","J","K","L","\n",
      "⇧","Z","X","C","V","B","N","M","←","\n",
      "#+="," ",".","-","_","" },
    { "1","2","3","4","5","6","7","8","9","0","\n",
      "!","@","#","$","%","^","&","*","(",")","\n",
      "-","_","=","+","[","]","{","}",";",":","\n",
      "'","\"",",",".","/","?","\\","|","~","←","\n",
      "ABC"," ","<",">","`","" },
};
static const lv_buttonmatrix_ctrl_t KB_CTRL[3][45] = {
    { WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),
      WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),
      WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),
      WD(3),WD(2),WD(2),WD(2),WD(2),WD(2),WD(2),WD(2),WD(3),
      WD(2),WD(7),WD(1),WD(1),WD(1) },
    { WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),
      WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),
      WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),
      WD(3)|LV_BUTTONMATRIX_CTRL_CHECKED,WD(2),WD(2),WD(2),WD(2),WD(2),WD(2),WD(2),WD(3),
      WD(2),WD(7),WD(1),WD(1),WD(1) },
    { WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),
      WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),
      WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),
      WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),WD(1),
      WD(2),WD(7),WD(1),WD(1),WD(1) },
};

static void on_key(lv_event_t *e)
{
    lv_obj_t *bm = lv_event_get_target(e);
    uint32_t id = lv_buttonmatrix_get_selected_button(bm);
    if (id == LV_BUTTONMATRIX_BUTTON_NONE || !focused_field) return;
    const char *k = lv_buttonmatrix_get_button_text(bm, id);
    if (!k) return;
    if (!strcmp(k, "⇧")) kb_mode = (kb_mode == KB_UPPER) ? KB_LOWER : KB_UPPER;
    else if (!strcmp(k, "#+=")) kb_mode = KB_SYMBOL;
    else if (!strcmp(k, "ABC")) kb_mode = KB_LOWER;
    else if (!strcmp(k, "←")) lv_textarea_delete_char(focused_field);
    else lv_textarea_add_text(focused_field, k);
    lv_buttonmatrix_set_map(bm, KB_MAP[kb_mode]);
    lv_buttonmatrix_set_ctrl_map(bm, KB_CTRL[kb_mode]);
}

static void on_field_text(lv_event_t *e)
{
    snprintf(lv_event_get_user_data(e), FIELD_MAX, "%s", lv_textarea_get_text(lv_event_get_target(e)));
}

static void on_field_tap(lv_event_t *e)
{
    if (focused_field) lv_obj_remove_state(focused_field, LV_STATE_FOCUSED);
    focused_field = lv_event_get_target(e);
    lv_obj_add_state(focused_field, LV_STATE_FOCUSED);
    typing_proxy = (focused_field == proxy_ta);
}

static lv_obj_t *field(int x, int y, int w, char *buf, int focused)
{
    lv_obj_t *t = lv_textarea_create(root);
    lv_obj_set_pos(t, x, y);
    lv_obj_set_size(t, w, 106);
    lv_textarea_set_one_line(t, true);
    lv_obj_set_click_focusable(t, false);
    lv_obj_set_style_text_font(t, font[F_MD], 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_FG), 0);
    lv_obj_set_style_text_color(t, lv_color_hex(C_DIM), LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_bg_color(t, lv_color_hex(C_WELL), 0);
    lv_obj_set_style_bg_opa(t, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(t, lv_color_hex(C_BDR), 0);
    lv_obj_set_style_border_color(t, lv_color_hex(C_BDR_HI), LV_STATE_FOCUSED);
    lv_obj_set_style_border_width(t, 2, 0);
    lv_obj_set_style_radius(t, 20, 0);
    lv_obj_set_style_pad_hor(t, 28, 0);
    lv_obj_set_style_pad_ver(t, 24, 0);
    lv_obj_set_style_border_color(t, lv_color_hex(C_FG), LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_border_width(t, 4, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_border_side(t, LV_BORDER_SIDE_LEFT, LV_PART_CURSOR | LV_STATE_FOCUSED);
    lv_obj_set_style_anim_duration(t, 500, LV_PART_CURSOR);
    if (buf) {
        lv_textarea_set_text(t, buf);
        lv_obj_add_event_cb(t, on_field_text, LV_EVENT_VALUE_CHANGED, buf);
    }
    if (focused) {
        focused_field = t;
        lv_obj_add_state(t, LV_STATE_FOCUSED);
    }
    lv_obj_add_event_cb(t, on_field_tap, LV_EVENT_CLICKED, NULL);
    return t;
}

static void draw_keyboard(void)
{
    kb = lv_buttonmatrix_create(root);
    lv_obj_set_pos(kb, M, 956);
    lv_obj_set_size(kb, W - 2 * M, 784);
    lv_obj_set_style_pad_all(kb, 0, 0);
    lv_obj_set_style_pad_row(kb, 16, 0);
    lv_obj_set_style_pad_column(kb, 16, 0);
    lv_obj_set_style_bg_opa(kb, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(kb, 0, 0);
    lv_obj_set_style_bg_color(kb, lv_color_hex(C_CARD_ALT), LV_PART_ITEMS);
    lv_obj_set_style_bg_opa(kb, LV_OPA_COVER, LV_PART_ITEMS);
    lv_obj_set_style_border_color(kb, lv_color_hex(C_BDR), LV_PART_ITEMS);
    lv_obj_set_style_border_width(kb, 2, LV_PART_ITEMS);
    lv_obj_set_style_radius(kb, 18, LV_PART_ITEMS);
    lv_obj_set_style_text_font(kb, font[F_MD_B], LV_PART_ITEMS);
    lv_obj_set_style_text_color(kb, lv_color_hex(C_FG), LV_PART_ITEMS);
    lv_obj_set_style_bg_color(kb, lv_color_hex(C_ACCENT), LV_PART_ITEMS | LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(kb, lv_color_hex(C_FG), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_obj_set_style_text_color(kb, lv_color_hex(C_BG), LV_PART_ITEMS | LV_STATE_CHECKED);
    lv_buttonmatrix_set_map(kb, KB_MAP[kb_mode]);
    lv_buttonmatrix_set_ctrl_map(kb, KB_CTRL[kb_mode]);
    lv_obj_add_event_cb(kb, on_key, LV_EVENT_VALUE_CHANGED, NULL);
}

/* ---- Screen 3: Account ---- */

static void on_account(lv_event_t *e)
{
    (void)e;
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "action", "account");
    cJSON_AddStringToObject(m, "user", lv_textarea_get_text(username_ta));
    cJSON_AddStringToObject(m, "password", lv_textarea_get_text(password_ta));
    cJSON_AddStringToObject(m, "confirm", lv_textarea_get_text(repeat_ta));
    ui_send(m);
}

static void build_account(const cJSON *m)
{
    const char *err = jstr(m, "error");
    int rx = 1560, rw = W - M - rx;

    lv_obj_set_pos(text(root, T(S_ACCOUNT_TITLE), F_TITLE_B, C_FG, 1340), M, 168);
    lv_obj_set_pos(text(root, T(S_ACCOUNT_SUB), F_BODY, C_MUTED, 1340), M, 286);
    lv_obj_set_pos(button(root, 640, 116, T(S_DEFAULT_ACCT), 0, on_action, "default_account"), M, 456);
    lv_obj_set_pos(button(root, 340, 116, T(S_BACK), 0, on_action, "back"), M, 756);

    username_ta = field(rx, 168, rw, NULL, 1);
    password_ta = field(rx, 304, rw, NULL, 0);
    repeat_ta   = field(rx, 440, rw, NULL, 0);
    lv_textarea_set_placeholder_text(username_ta, T(S_USER));
    lv_textarea_set_placeholder_text(password_ta, T(S_PASSWORD));
    lv_textarea_set_placeholder_text(repeat_ta, T(S_REPEAT));
    lv_textarea_set_password_mode(password_ta, true);
    lv_textarea_set_password_mode(repeat_ta, true);

    if (err) {
        int sid = !strcmp(err, "user") ? S_BAD_USER : !strcmp(err, "reserved") ? S_RESERVED : S_BAD_PASSWORD;
        lv_obj_set_pos(text(root, T(sid), F_BODY, C_AMBER, rw), rx, 578);
    }
    lv_obj_set_pos(button(root, rw, 116, T(S_CONTINUE), 1, on_account, NULL), rx, 756);
    draw_keyboard();
}

/* ---- Screen 4: Wi-Fi (Always has Back + Rescan + Async status + Continue when online) ---- */

static void on_ssid(lv_event_t *e)
{
    const char *s = lv_event_get_user_data(e);
    if (strcmp(s, sel_ssid)) psk[0] = 0;
    snprintf(sel_ssid, sizeof sel_ssid, "%s", s);
    redraw();
}

static void on_show(lv_event_t *e) { (void)e; psk_shown ^= 1; redraw(); }

static void on_connect(lv_event_t *e)
{
    (void)e;
    if (!sel_ssid[0]) return;
    snprintf(tried_ssid, sizeof tried_ssid, "%s", sel_ssid);
    cJSON *m = cJSON_CreateObject();
    cJSON_AddStringToObject(m, "action", "wifi_connect");
    cJSON_AddStringToObject(m, "ssid", sel_ssid);
    cJSON_AddStringToObject(m, "psk", psk);
    cJSON_AddStringToObject(m, "proxy", proxy);
    ui_send(m);
}

static void signal_bars(lv_obj_t *p, int level)
{
    for (int i = 0; i < 4; i++)
        box(p, 36 + i * 16, 70 - (i + 1) * 12, 10, (i + 1) * 12, i < level ? C_FG : C_BDR, -1, 0, 3);
}

static void build_wifi(const cJSON *m)
{
    char a[256];
    const char *connecting = jstr(m, "connecting");
    const char *connected_ssid = jstr(m, "connected_ssid");
    const char *connected_ip = jstr(m, "connected_ip");
    const char *error = jstr(m, "error");
    int scanning = jbool(m, "scanning");
    int can_continue = jbool(m, "can_continue");

    if (connecting) snprintf(sel_ssid, sizeof sel_ssid, "%s", connecting);

    lv_obj_set_pos(text(root, T(S_WIFI_TITLE), F_TITLE_B, C_FG, 0), M, 158);
    snprintf(a, sizeof a, T(S_WIFI_NEED), jnum(m, "download_gib", 14.8));
    lv_obj_set_pos(text(root, a, F_SM, C_MUTED, 840), M, 252);

    /* Back & Scan buttons cleanly aligned at top-right of left pane */
    lv_obj_t *bk = button(root, 220, 96, T(S_BACK), 0, on_action, "back");
    lv_obj_set_pos(bk, M + 1360 - 460, 166);
    lv_obj_t *sc = button(root, 220, 96, T(S_SCAN), 0, on_action, "wifi_scan");
    lv_obj_set_pos(sc, M + 1360 - 220, 166);

    lv_obj_t *list = box(root, M, 326, 1360, 588, C_CARD, C_BDR, 2, 24);
    lv_obj_set_scrollable(list, true);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_style_pad_all(list, 14, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 8, 0);

    const cJSON *nets = cJSON_GetObjectItemCaseSensitive(m, "networks"), *n;
    int net_cnt = cJSON_IsArray(nets) ? cJSON_GetArraySize(nets) : 0;
    if (net_cnt == 0) {
        lv_obj_set_flex_align(list, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        text(list, T(scanning ? S_SCANNING : S_NO_NETS), F_BODY, C_MUTED, 0);
    }
    cJSON_ArrayForEach(n, nets) {
        const char *ssid = jstr(n, "ssid");
        if (!ssid) continue;
        int sel = !strcmp(ssid, sel_ssid);
        int is_conn = (connected_ssid && !strcmp(ssid, connected_ssid));
        lv_obj_t *row = box(list, 0, 0, 1326, 98, sel ? C_SEL : -1, sel ? C_BDR_HI : -1, 2, 18);
        lv_obj_set_clickable(row, true);
        lv_obj_set_style_bg_color(row, lv_color_hex(C_SEL), LV_STATE_PRESSED);
        lv_obj_set_style_bg_opa(row, LV_OPA_COVER, LV_STATE_PRESSED);
        lv_obj_add_event_cb(row, on_ssid, LV_EVENT_CLICKED, (void *)ssid);
        signal_bars(row, (int)jnum(n, "signal", 0));
        lv_obj_t *sl = text(row, ssid, F_MD, is_conn ? C_GREEN : C_FG, 0);
        lv_label_set_long_mode(sl, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_width(sl, 920);
        lv_obj_align(sl, LV_ALIGN_LEFT_MID, 132, 0);
        if (is_conn)
            lv_obj_align(text(row, lang ? "Connected" : "已连接", F_SM, C_GREEN, 0), LV_ALIGN_RIGHT_MID, -32, 0);
        else if (!jbool(n, "secure"))
            lv_obj_align(text(row, T(S_OPEN), F_SM, C_MUTED, 0), LV_ALIGN_RIGHT_MID, -32, 0);
    }

    int rx = 1560, rw = W - M - rx;
    lv_obj_set_pos(text(root, T(S_NETWORK), F_SM, C_MUTED, 0), rx, 162);
    lv_obj_t *sn = text(root, sel_ssid[0] ? sel_ssid : T(S_PICK_NET), F_LG_B, sel_ssid[0] ? C_FG : C_DIM, 0);
    lv_label_set_long_mode(sn, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_width(sn, rw);
    lv_obj_set_pos(sn, rx, 206);

    lv_obj_set_pos(text(root, T(S_PASSWORD), F_SM, C_MUTED, 0), rx, 294);
    ta = field(rx, 338, rw - 260, psk, !typing_proxy);
    lv_textarea_set_password_bullet(ta, "•");
    lv_textarea_set_password_mode(ta, !psk_shown);
    lv_obj_t *sh = button(root, 240, 106, T(psk_shown ? S_HIDE : S_SHOW), 0, on_show, NULL);
    lv_obj_set_pos(sh, W - M - 240, 338);

    lv_obj_set_pos(text(root, T(S_PROXY), F_SM, C_MUTED, 0), rx, 466);
    proxy_ta = field(rx, 510, rw, proxy, typing_proxy);
    lv_textarea_set_placeholder_text(proxy_ta, T(S_PROXY_HINT));

    int is_online = (connected_ip && *connected_ip);
    int btn_w = is_online ? (rw - 24) / 2 : rw;
    lv_obj_t *go = button(root, btn_w, 114, T(S_CONNECT), 1, on_connect, NULL);
    lv_obj_set_pos(go, rx, 650);
    if (!sel_ssid[0] || connecting)
        lv_obj_set_style_bg_opa(go, LV_OPA_40, 0);
    if (is_online) {
        lv_obj_t *cont = button(root, rw - btn_w - 24, 114,
                                T(can_continue ? S_SKIP_CONT : S_WIFI_DONE),
                                2, on_action, can_continue ? "wifi_continue" : "back");
        lv_obj_set_pos(cont, rx + btn_w + 24, 650);
    }

    uint32_t msg_col = C_MUTED;
    if (connecting) {
        snprintf(a, sizeof a, T(S_CONNECTING), connecting);
        msg_col = C_FG;
    } else if (error && (!tried_ssid[0] || !strcmp(sel_ssid, tried_ssid))) {
        snprintf(a, sizeof a, "%s",
                 !strcmp(error, "auth") ? T(S_ERR_AUTH) :
                 !strcmp(error, "dhcp") ? T(S_ERR_DHCP) :
                 !strcmp(error, "dns") ? T(S_ERR_DNS) :
                 !strcmp(error, "proxy") ? T(S_ERR_PROXY) :
                 !strcmp(error, "timeout") ? T(S_ERR_TIMEOUT) : error);
        msg_col = C_AMBER;
    } else if (connected_ssid && *connected_ssid && connected_ip && *connected_ip) {
        snprintf(a, sizeof a, T(S_WIFI_READY), connected_ssid, connected_ip);
        msg_col = C_GREEN;
    } else {
        a[0] = 0;
    }
    lv_obj_set_pos(text(root, a, F_BODY, msg_col, rw), rx, 796);
    draw_keyboard();
}

/* ---- Screen 5: Confirm ---- */

static void hold_tick(lv_timer_t *t)
{
    (void)t;
    if (!hold_fill || hold_fired || !hold_start) return;
    uint32_t e = lv_tick_elaps(hold_start);
    int32_t full = lv_obj_get_width(lv_obj_get_parent(hold_fill));
    lv_obj_set_width(hold_fill, (int32_t)((int64_t)full * (e > 2000 ? 2000 : e) / 2000));
    if (e >= 2000) {
        hold_fired = 1;
        lv_label_set_text(hold_label, T(S_STARTING));
        send_action("confirm", NULL, NULL, NULL, NULL);
    }
}

static void on_hold(lv_event_t *e)
{
    lv_event_code_t c = lv_event_get_code(e);
    if (hold_fired) return;
    if (c == LV_EVENT_PRESSED) {
        hold_start = lv_tick_get();
        if (!hold_start) hold_start = 1;
    } else {
        hold_start = 0;
        lv_obj_set_width(hold_fill, 0);
    }
}

static void list_bullets(lv_obj_t *p, const cJSON *arr, uint32_t color)
{
    const cJSON *it;
    cJSON_ArrayForEach(it, arr) {
        if (!cJSON_IsString(it)) continue;
        char a[200];
        snprintf(a, sizeof a, "•  %s", name_of(DATA_NAMES, it->valuestring));
        text(p, a, F_MD, color, 1680);
    }
}

static void build_confirm(const cJSON *m)
{
    char a[256];
    lv_obj_t *card = box(root, 0, 0, 1840, LV_SIZE_CONTENT, C_CARD, C_BDR, 2, 32);
    lv_obj_set_style_pad_all(card, 64, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 20, 0);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 24);

    text(card, T(S_CONFIRM_TITLE), F_TITLE_B, C_FG, 0);
    const cJSON *erase = cJSON_GetObjectItemCaseSensitive(m, "erase");
    if (cJSON_IsArray(erase) && cJSON_GetArraySize(erase) > 0) {
        text(card, T(S_ERASE), F_SM, C_AMBER, 0);
        list_bullets(card, erase, C_AMBER);
    }
    const cJSON *keep = cJSON_GetObjectItemCaseSensitive(m, "keep");
    if (cJSON_IsArray(keep) && cJSON_GetArraySize(keep) > 0) {
        text(card, T(S_KEEP), F_SM, C_GREEN, 0);
        list_bullets(card, keep, C_FG);
    }
    char sizes[256] = "";
    const cJSON *p;
    cJSON_ArrayForEach(p, cJSON_GetObjectItemCaseSensitive(m, "sizes")) {
        const cJSON *id = cJSON_GetArrayItem(p, 0), *gb = cJSON_GetArrayItem(p, 1);
        size_t len = strlen(sizes);
        snprintf(sizes + len, sizeof sizes - len, "%s%s %d GB", len ? "  ·  " : "",
                 name_of(SYSTEM_NAMES, cJSON_IsString(id) ? id->valuestring : "?"),
                 cJSON_IsNumber(gb) ? gb->valueint : 0);
    }
    if (*sizes) {
        snprintf(a, sizeof a, T(S_SIZES), sizes);
        text(card, a, F_BODY, C_MUTED, 0);
    }
    snprintf(a, sizeof a, T(S_MINUTES), (int)jnum(m, "minutes", 10));
    text(card, a, F_BODY, C_MUTED, 0);

    box(card, 0, 0, 1, 24, -1, -1, 0, 0);
    lv_obj_t *row = box(card, 0, 0, 1712, 128, -1, -1, 0, 0);
    lv_obj_t *bk = button(row, 380, 128, T(S_BACK), 0, on_action, "back");
    lv_obj_align(bk, LV_ALIGN_LEFT_MID, 0, 0);

    lv_obj_t *hold = box(row, 0, 0, 760, 128, C_ACCENT, -1, 0, 22);
    lv_obj_align(hold, LV_ALIGN_RIGHT_MID, 0, 0);
    lv_obj_set_style_clip_corner(hold, true, 0);
    lv_obj_set_clickable(hold, true);
    hold_fill = box(hold, 0, 0, 0, 128, C_AMBER, -1, 0, 0);
    lv_obj_set_clickable(hold_fill, false);
    hold_label = text(hold, T(hold_fired ? S_STARTING : S_HOLD), F_MD_B, C_FG, 0);
    lv_obj_center(hold_label);
    lv_obj_add_event_cb(hold, on_hold, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(hold, on_hold, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(hold, on_hold, LV_EVENT_PRESS_LOST, NULL);
}

/* ---- Screen 6: Progress ---- */

static void fill_steps(const cJSON *m)
{
    lv_obj_clean(pg_steps);
    const cJSON *s;
    cJSON_ArrayForEach(s, cJSON_GetObjectItemCaseSensitive(m, "steps")) {
        const char *state = jstr(s, "state") ? jstr(s, "state") : "pending";
        lv_obj_t *row = box(pg_steps, 0, 0, 1100, 118, -1, -1, 0, 0);
        int done = !strcmp(state, "done"), act = !strcmp(state, "active");
        lv_obj_t *dot = box(row, 0, 0, 56, 56, done ? C_GREEN : (act ? C_ACCENT : -1),
                            (done || act) ? -1 : C_BDR, 3, 28);
        lv_obj_align(dot, LV_ALIGN_LEFT_MID, 0, 0);
        if (done) lv_obj_center(text(dot, "✓", F_SM, 0x052E16, 0));
        lv_obj_t *l = text(row, name_of(STEP_NAMES, jstr(s, "id")), F_MD_B, (done || act) ? C_FG : C_DIM, 0);
        lv_obj_align(l, LV_ALIGN_LEFT_MID, 88, 0);
    }
}

static void update_progress(const cJSON *m)
{
    char a[128];
    int pct = (int)jnum(m, "percent", 0);
    snprintf(a, sizeof a, "%d%%", pct);
    lv_label_set_text(pg_pct, a);
    lv_bar_set_value(pg_bar, pct, LV_ANIM_OFF);
    double eta = jnum(m, "eta_s", -1);
    if (eta < 0) a[0] = 0;
    else if (eta < 60) snprintf(a, sizeof a, "%s", T(S_ETA_LESS));
    else snprintf(a, sizeof a, T(S_ETA_MIN), (int)((eta + 59) / 60));
    lv_label_set_text(pg_eta, a);
    fill_steps(m);
}

static void build_progress(const cJSON *m)
{
    int is_upd = (jstr(m, "mode") && !strcmp(jstr(m, "mode"), "update"));
    lv_obj_t *left = stack(root, LV_FLEX_FLOW_COLUMN, 22);
    lv_obj_align(left, LV_ALIGN_LEFT_MID, M, 20);
    text(left, T(is_upd ? S_UPDATING : S_INSTALLING), F_LG_B, C_MUTED, 0);
    pg_pct = text(left, "0%", F_BIG_B, C_FG, 0);
    pg_eta = text(left, "", F_MD, C_MUTED, 0);
    pg_bar = lv_bar_create(left);
    lv_obj_set_size(pg_bar, 1320, 26);
    lv_bar_set_range(pg_bar, 0, 100);
    lv_obj_set_style_radius(pg_bar, 13, 0);
    lv_obj_set_style_radius(pg_bar, 13, LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(pg_bar, lv_color_hex(C_WELL), 0);
    lv_obj_set_style_bg_opa(pg_bar, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(pg_bar, lv_color_hex(C_ACCENT), LV_PART_INDICATOR);
    lv_obj_set_style_bg_opa(pg_bar, LV_OPA_COVER, LV_PART_INDICATOR);
    box(left, 0, 0, 1, 24, -1, -1, 0, 0);
    lv_obj_t *hint = box(left, 0, 0, 1320, LV_SIZE_CONTENT, C_CARD, C_AMBER, 2, 22);
    lv_obj_set_style_pad_all(hint, 32, 0);
    text(hint, T(S_CHARGER), F_BODY, C_AMBER, 1250);

    pg_steps = box(root, 0, 0, 1200, LV_SIZE_CONTENT, C_CARD, C_BDR, 2, 28);
    lv_obj_set_style_pad_all(pg_steps, 48, 0);
    lv_obj_set_flex_flow(pg_steps, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(pg_steps, 8, 0);
    lv_obj_align(pg_steps, LV_ALIGN_RIGHT_MID, -M, 20);
    update_progress(m);
}

/* ---- Screen 7 & 8: Done & Error ---- */

static void done_tick(lv_timer_t *t)
{
    (void)t;
    if (strcmp(cur_screen, "done") || countdown <= 0) return;
    if (--countdown == 0) send_action("reboot", NULL, NULL, NULL, NULL);
    redraw();
}

static void on_reboot(lv_event_t *e) { (void)e; countdown = 0; send_action("reboot", NULL, NULL, NULL, NULL); }

static void build_done(const cJSON *m)
{
    (void)m;
    char a[128];
    lv_obj_t *col = stack(root, LV_FLEX_FLOW_COLUMN, 32);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_center(col);
    lv_obj_t *c = box(col, 0, 0, 160, 160, C_GREEN, -1, 0, 80);
    lv_obj_center(text(c, "✓", F_HERO_B, 0x052E16, 0));
    text(col, T(S_DONE), F_HERO_B, C_FG, 0);
    if (countdown > 0) {
        snprintf(a, sizeof a, T(S_REBOOT_IN), countdown);
        text(col, a, F_MD, C_MUTED, 0);
    }
    button(col, 560, 128, T(S_REBOOT_NOW), 1, on_reboot, NULL);
}

static void build_error(const cJSON *m)
{
    char a[256];
    lv_obj_t *card = box(root, 0, 0, 1960, LV_SIZE_CONTENT, C_CARD, C_BDR, 2, 32);
    lv_obj_set_style_pad_all(card, 64, 0);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 24, 0);
    lv_obj_align(card, LV_ALIGN_CENTER, 0, 20);

    text(card, T(S_ERR_TITLE), F_TITLE_B, C_FG, 0);
    snprintf(a, sizeof a, T(S_ERR_STEP), name_of(STEP_NAMES, jstr(m, "step")));
    text(card, a, F_MD_B, C_AMBER, 0);

    const char *detail = jstr(m, "detail");
    if (detail && *detail) {
        lv_obj_t *d = box(card, 0, 0, 1832, LV_SIZE_CONTENT, C_WELL, C_BDR, 1, 20);
        lv_obj_set_style_pad_all(d, 32, 0);
        text(d, detail, F_BODY, C_FG, 1760);
    }
    lv_obj_t *row = stack(card, LV_FLEX_FLOW_ROW, 28);
    button(row, 420, 120, T(S_RETRY), 1, on_action, "back");
    button(row, 340, 120, T(S_REBOOT_BTN), 0, on_action, "reboot");
    button(row, 340, 120, T(S_POWEROFF_BTN), 0, on_action, "poweroff");
}

static void draw(const cJSON *m, int entering)
{
    const char *s = jstr(m, "screen");
    if (!s) return;
    if (!entering && !strcmp(s, "progress") && !strcmp(cur_screen, "progress") && pg_pct) {
        update_progress(m);
        return;
    }
    snprintf(cur_screen, sizeof cur_screen, "%s", s);
    lv_obj_clean(root);
    ta = proxy_ta = kb = focused_field = username_ta = password_ta = repeat_ta = NULL;
    hold_fill = hold_label = pg_pct = pg_eta = pg_bar = pg_steps = NULL;
    hold_start = 0;
    hold_fired = 0;

    draw_frame(m);
    if (!strcmp(s, "welcome")) build_welcome(m);
    else if (!strcmp(s, "layouts")) build_layouts(m);
    else if (!strcmp(s, "account")) build_account(m);
    else if (!strcmp(s, "wifi")) build_wifi(m);
    else if (!strcmp(s, "confirm")) build_confirm(m);
    else if (!strcmp(s, "progress")) build_progress(m);
    else if (!strcmp(s, "done")) {
        if (entering) countdown = (int)jnum(m, "reboot_s", 10);
        build_done(m);
    } else if (!strcmp(s, "error")) build_error(m);
}

static void redraw(void)
{
    if (cur) draw(cur, 0);
}

void ui_show(cJSON *msg)
{
    const char *s = jstr(msg, "screen");
    int entering = !cur || !s || strcmp(s, cur_screen);
    cJSON_Delete(cur);
    cur = msg;
    draw(cur, entering);
}

static int find_label(lv_obj_t *o, const char *want, lv_point_t *pt)
{
    if (lv_obj_check_type(o, &lv_label_class) && !strcmp(lv_label_get_text(o), want)) {
        lv_area_t a;
        lv_obj_get_coords(o, &a);
        pt->x = (a.x1 + a.x2) / 2;
        pt->y = (a.y1 + a.y2) / 2;
        return 1;
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++)
        if (find_label(lv_obj_get_child(o, i), want, pt))
            return 1;
    return 0;
}

int ui_locate(const char *label, lv_point_t *pt)
{
    return root ? find_label(root, label, pt) : 0;
}

int ui_init(lv_display_t *disp, const char *font_path, int english)
{
    char path[4096];
    lang = english ? 1 : 0;
    if (!font_path)
        font_path = getenv("ERHAI_UI_FONT");
    if (!font_path) {
        ssize_t n = readlink("/proc/self/exe", path, sizeof path - 64);
        if (n > 0) {
            path[n] = 0;
            char *slash = strrchr(path, '/');
            strcpy(slash ? slash + 1 : path, "NotoSansCJKsc-Regular.otf");
            font_path = path;
        }
    }
    if (!font_path || access(font_path, R_OK) != 0) {
        fprintf(stderr, "cannot access font %s\n", font_path ? font_path : "(none)");
        return -1;
    }
    /* Note: LVGL 9.6 lv_init() already calls lv_freetype_init(LV_FREETYPE_CACHE_FT_GLYPH_CNT). */
    for (int i = 0; i < F_COUNT; i++) {
        font[i] = lv_freetype_font_create(font_path, LV_FREETYPE_FONT_RENDER_MODE_BITMAP,
                                          (uint32_t)FONT_PX[i], FONT_STY[i]);
        if (!font[i]) {
            fprintf(stderr, "lv_freetype_font_create failed for size %d (%s)\n", FONT_PX[i], font_path);
            return -1;
        }
    }

    root = lv_display_get_screen_active(disp);
    lv_obj_set_scrollable(root, false);
    lv_obj_set_style_bg_color(root, lv_color_hex(C_BG), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(root, font[F_BODY], 0);
    lv_obj_set_style_text_color(root, lv_color_hex(C_FG), 0);
    lv_timer_create(hold_tick, 30, NULL);
    done_timer = lv_timer_create(done_tick, 1000, NULL);
    draw_frame(NULL);
    return 0;
}
