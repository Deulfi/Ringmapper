#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <dirent.h>
#include <signal.h>
#include <poll.h>
#include <sys/inotify.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include "glide.h"

#define CONFIG_PATH "/data/adb/modules/ring_mapper/config.txt" /* default; override with argv[1] */
#define CLAMP(v, hi) ((v) < 0 ? 0 : (v) > (hi) ? (hi) : (v))

static int SCREEN_W = 1080, SCREEN_H = 2400; /* fallback if detection fails */

enum { UP, DOWN, LEFT, RIGHT, DIRS };
static const char *const DIR_NAMES[DIRS] = { "up", "down", "left", "right" };

typedef struct {
    char name[64], action[DIRS][32];
    int mult[DIRS];
    int swipe_duration_ms;
} config_t;

/* Leaves cfg alone if the file can't be read. */
static int load_config(config_t *cfg, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;

    memset(cfg, 0, sizeof(*cfg));
    strcpy(cfg->name, "JX-11");
    for (int d = 0; d < DIRS; d++) { strcpy(cfg->action[d], "none"); cfg->mult[d] = 1; }
    cfg->swipe_duration_ms = 200;

    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *val = strchr(line, '=');
        if (!val) continue;
        *val++ = 0;
        val[strcspn(val, "\r\n")] = 0;
        if (!strcmp(line, "name")) snprintf(cfg->name, sizeof(cfg->name), "%s", val);
        else if (!strcmp(line, "swipe_duration_ms")) cfg->swipe_duration_ms = atoi(val);
        else for (int d = 0; d < DIRS; d++) {
            size_t n = strlen(DIR_NAMES[d]);
            if (strncmp(line, DIR_NAMES[d], n)) continue;
            if (!line[n]) snprintf(cfg->action[d], sizeof(cfg->action[d]), "%s", val);
            else if (!strcmp(line + n, "_mult")) cfg->mult[d] = atoi(val);
        }
    }
    fclose(f);
    return 0;
}

/* Path and name of a /dev/input entry; 0 if it isn't a readable event device.
   EVIOCGNAME also works as the adb/Shizuku shell user (input group), which may
   not read /proc/bus/input/devices on newer Android. */
static int read_device(const char *entry, char path[64], char name[256]) {
    if (strncmp(entry, "event", 5)) return 0;
    snprintf(path, 64, "/dev/input/%s", entry);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    memset(name, 0, 256);
    int ok = ioctl(fd, EVIOCGNAME(255), name) >= 0;
    close(fd);
    return ok;
}

static int find_device(const char *name, char path[64]) {
    DIR *d = opendir("/dev/input");
    if (!d) return -1;
    struct dirent *e;
    char devname[256];
    int rc = -1;
    while (rc < 0 && (e = readdir(d)))
        if (read_device(e->d_name, path, devname) && !strcmp(devname, name)) rc = 0;
    closedir(d);
    return rc;
}

static void list_devices(void) {
    DIR *d = opendir("/dev/input");
    if (!d) { perror("/dev/input"); return; }
    struct dirent *e;
    char path[64], name[256];
    while ((e = readdir(d)))
        if (read_device(e->d_name, path, name)) printf("%s\t%s\n", path, name);
    closedir(d);
}

static void detect_screen_size(void) {
    FILE *fp = popen("wm size", "r");
    if (!fp) return;
    char line[128];
    while (fgets(line, sizeof(line), fp)) {
        int w, h;
        if (sscanf(line, "Physical size: %dx%d", &w, &h) == 2) {
            SCREEN_W = w; SCREEN_H = h;
        }
    }
    pclose(fp);
}

static void ev_raw(int ui, int type, int code, int value) {
    struct input_event ev = {0};
    ev.type = type; ev.code = code; ev.value = value;
    write(ui, &ev, sizeof(ev));
}

/* one event as a frame of its own */
static void emit(int ui, int type, int code, int value) {
    ev_raw(ui, type, code, value);
    ev_raw(ui, EV_SYN, SYN_REPORT, 0);
}

/* Names and creates the device opened as ui, or closes it and returns -1.
   Uses the old uinput_user_dev setup: UI_DEV_SETUP needs kernel 4.5, and
   phones with Android 8 can have an older one. */
static int create_uinput(int ui, struct uinput_user_dev *ud, const char *name, int bustype, int product) {
    strcpy(ud->name, name);
    ud->id.bustype = bustype; ud->id.vendor = 0x1234; ud->id.product = product; ud->id.version = 1;
    if (write(ui, ud, sizeof(*ud)) != (ssize_t)sizeof(*ud) || ioctl(ui, UI_DEV_CREATE) < 0) { close(ui); return -1; }
    return ui;
}

static int setup_wheel(void) {
    int ui = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (ui < 0) return -1;
    ioctl(ui, UI_SET_EVBIT, EV_KEY);
    ioctl(ui, UI_SET_KEYBIT, BTN_LEFT);
    ioctl(ui, UI_SET_EVBIT, EV_REL);
    ioctl(ui, UI_SET_RELBIT, REL_X);
    ioctl(ui, UI_SET_RELBIT, REL_Y);
    ioctl(ui, UI_SET_RELBIT, REL_WHEEL);
    struct uinput_user_dev ud = {0};
    return create_uinput(ui, &ud, "ring-scroll-wheel", BUS_USB, 0x5678);
}

/* action name -> Linux key code for the virtual "ring-keys" device.
   Android maps these through Generic.kl to the listed KEYCODE_*.
   Only non-letter keys are declared, so Android does NOT treat the device
   as a hardware keyboard (the on-screen keyboard keeps working). */
static const struct { const char *name; int linux_key; } KEY_ACTIONS[] = {
    { "dpad_up",          KEY_UP },
    { "dpad_down",        KEY_DOWN },
    { "dpad_left",        KEY_LEFT },         /* prev chapter/page in many readers */
    { "dpad_right",       KEY_RIGHT },        /* next chapter/page in many readers */
    { "page_prev",        KEY_LEFT },         /* legacy alias of dpad_left */
    { "page_next",        KEY_RIGHT },        /* legacy alias of dpad_right */
    { "page_up",          KEY_PAGEUP },
    { "page_down",        KEY_PAGEDOWN },
    { "volume_up",        KEY_VOLUMEUP },     /* page turn in Moon+/Librera/ReadEra etc. */
    { "volume_down",      KEY_VOLUMEDOWN },
    { "media_prev",       KEY_PREVIOUSSONG }, /* audiobook prev chapter */
    { "media_next",       KEY_NEXTSONG },     /* audiobook next chapter */
    { "media_play_pause", KEY_PLAYPAUSE },
    { "space",            KEY_SPACE },
    { "enter",            KEY_ENTER },
    { "back",             KEY_BACK },
    { NULL, 0 }
};

static int linux_key_for(const char *action) {
    for (int i = 0; KEY_ACTIONS[i].name; i++)
        if (!strcmp(action, KEY_ACTIONS[i].name)) return KEY_ACTIONS[i].linux_key;
    return 0;
}

static int is_scroll(const char *action) { return !strcmp(action, "scroll_up") || !strcmp(action, "scroll_down"); }
static int is_touch(const char *action) { return !strcmp(action, "swipe") || !strcmp(action, "ring_swipe"); }

/* does any direction use this kind of action? */
static int uses(const config_t *cfg, int (*kind)(const char *)) {
    for (int d = 0; d < DIRS; d++) if (kind(cfg->action[d])) return 1;
    return 0;
}

static int setup_keys(void) {
    int ui = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (ui < 0) return -1;
    ioctl(ui, UI_SET_EVBIT, EV_KEY);
    for (int i = 0; KEY_ACTIONS[i].name; i++) ioctl(ui, UI_SET_KEYBIT, KEY_ACTIONS[i].linux_key);
    struct uinput_user_dev ud = {0};
    return create_uinput(ui, &ud, "ring-keys", BUS_VIRTUAL, 0x5679);
}

/* Push the (unavoidable) pointer against the right screen edge.
   The arrow is drawn right of its hotspot, so at the right edge it is almost
   entirely off screen, while the hotspot stays over the app (the bottom edge
   would put it over the nav bar and scrolling would stop working).
   Android scales mouse deltas by the pointer speed setting (down to ~1/8 on
   older versions), so push far in several steps; it clamps at the edge. */
static void push_cursor_right(int ui, int steps) {
    for (int i = 0; i < steps; i++) emit(ui, EV_REL, REL_X, 500);
}

static void do_action(int ui_wheel, int ui_keys, const char *action) {
    if (is_scroll(action)) {
        if (ui_wheel < 0) return;
        push_cursor_right(ui_wheel, 6);          /* keep it parked, e.g. after a rotation */
        emit(ui_wheel, EV_REL, REL_WHEEL, !strcmp(action, "scroll_up") ? 1 : -1);
        return;
    }

    /* "key:<android keycode>": has no fixed Linux key, so it goes through `input` */
    if (!strncmp(action, "key:", 4)) {
        int kc = atoi(action + 4);
        if (kc <= 0 || kc >= 1000) return;
        char cmd[48];
        snprintf(cmd, sizeof(cmd), "input keyevent %d", kc);
        system(cmd);
        return;
    }

    int k = linux_key_for(action);
    if (k && ui_keys >= 0) {
        emit(ui_keys, EV_KEY, k, 1);
        emit(ui_keys, EV_KEY, k, 0);
    }
}

/* ---- virtual touchscreen ("swipe" and "ring_swipe") ---- */

/* The kernel drops an ABS value equal to the previous one on that device (also
   across gestures), and Android then reads the missing axis as 0, the screen
   edge (a touch starting at x=0 is a back gesture with gesture navigation). So
   never repeat the last value sent: shift it by 1 px instead. One state per
   finger (slot), reset when the device is created. */
static int g_touch_last_x[2], g_touch_last_y[2];

static void touch_no_repeat(int slot, int *rx, int *ry) {
    if (*rx == g_touch_last_x[slot]) *rx += *rx < SCREEN_W - 1 ? 1 : -1;
    if (*ry == g_touch_last_y[slot]) *ry += *ry < SCREEN_H - 1 ? 1 : -1;
    g_touch_last_x[slot] = *rx; g_touch_last_y[slot] = *ry;
}

/* The axes cover the panel in its natural orientation, like a built-in
   touchscreen: Android rotates the coordinates itself. */
static int setup_touch(void) {
    int ui = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (ui < 0) return -1;
    ioctl(ui, UI_SET_EVBIT, EV_KEY);
    ioctl(ui, UI_SET_KEYBIT, BTN_TOUCH);
    ioctl(ui, UI_SET_KEYBIT, BTN_TOOL_FINGER);
    ioctl(ui, UI_SET_EVBIT, EV_ABS);
    ioctl(ui, UI_SET_ABSBIT, ABS_X);
    ioctl(ui, UI_SET_ABSBIT, ABS_Y);
    ioctl(ui, UI_SET_ABSBIT, ABS_MT_SLOT);
    ioctl(ui, UI_SET_ABSBIT, ABS_MT_TRACKING_ID);
    ioctl(ui, UI_SET_ABSBIT, ABS_MT_POSITION_X);
    ioctl(ui, UI_SET_ABSBIT, ABS_MT_POSITION_Y);
    ioctl(ui, UI_SET_PROPBIT, INPUT_PROP_DIRECT); /* touchscreen, not touchpad */
    struct uinput_user_dev ud = {0};
    ud.absmax[ABS_X] = ud.absmax[ABS_MT_POSITION_X] = SCREEN_W - 1;
    ud.absmax[ABS_Y] = ud.absmax[ABS_MT_POSITION_Y] = SCREEN_H - 1;
    ud.absmax[ABS_MT_SLOT] = 1;                  /* two fingers, for gliding */
    ud.absmax[ABS_MT_TRACKING_ID] = 65535;
    if (create_uinput(ui, &ud, "ring-touch", BUS_VIRTUAL, 0x567a) < 0) return -1;
    memset(g_touch_last_x, 0, sizeof(g_touch_last_x));   /* a new device starts at 0 */
    memset(g_touch_last_y, 0, sizeof(g_touch_last_y));
    usleep(300000);                              /* let Android register the device */
    return ui;
}

/* Display rotation 0..3. Started with popen at finger-down so dumpsys runs while
   the finger is still on the ring; read (and drained) at lift. */
#define ROT_CMD "dumpsys window displays 2>/dev/null | grep -E 'mCurrentRotation=|mRotation=[0-3]'"
static FILE *g_rot_fp = NULL;

static void rotation_prefetch(void) { if (!g_rot_fp) g_rot_fp = popen(ROT_CMD, "r"); }

static int rotation_read(void) {
    FILE *fp = g_rot_fp ? g_rot_fp : popen(ROT_CMD, "r");
    g_rot_fp = NULL;
    if (!fp) return 0;
    char line[160]; int rot = -1;
    while (fgets(line, sizeof(line), fp)) {      /* read all: dumpsys never hits a closed pipe */
        if (rot >= 0) continue;
        char *p;
        if ((p = strstr(line, "ROTATION_"))) {   /* Android 10+: mCurrentRotation=ROTATION_90 */
            int deg = atoi(p + 9);
            rot = deg == 90 ? 1 : deg == 180 ? 2 : deg == 270 ? 3 : 0;
        } else if ((p = strstr(line, "mRotation=")) && p[10] >= '0' && p[10] <= '3') {
            rot = p[10] - '0';                   /* older: mRotation=1 */
        }
    }
    pclose(fp);
    return rot < 0 ? 0 : rot;
}

static void rotation_drop(void) { if (g_rot_fp) rotation_read(); }

/* display coords (current rotation) -> raw panel coords (natural orientation) */
static void display_to_raw(int rot, int dx, int dy, int *rx, int *ry) {
    int W = SCREEN_W - 1, H = SCREEN_H - 1;
    switch (rot) {
    case 1:  *rx = W - dy; *ry = dx;     break;
    case 2:  *rx = W - dx; *ry = H - dy; break;
    case 3:  *rx = dy;     *ry = H - dx; break;
    default: *rx = dx;     *ry = dy;     break;
    }
}

/* One frame for one finger; x, y are display coords (ignored for TOUCH_UP). */
static void touch(int ui, int what, int slot, int rot, int x, int y) {
    static int tid = 0, fingers = 0;
    ev_raw(ui, EV_ABS, ABS_MT_SLOT, slot);
    if (what == TOUCH_UP) {
        ev_raw(ui, EV_ABS, ABS_MT_TRACKING_ID, -1);
    } else {
        int rx, ry;
        display_to_raw(rot, x, y, &rx, &ry);
        touch_no_repeat(slot, &rx, &ry);
        if (what == TOUCH_DOWN) {
            tid = (tid + 1) & 0xffff;
            ev_raw(ui, EV_ABS, ABS_MT_TRACKING_ID, tid);
        }
        ev_raw(ui, EV_ABS, ABS_MT_POSITION_X, rx);
        ev_raw(ui, EV_ABS, ABS_MT_POSITION_Y, ry);
        ev_raw(ui, EV_ABS, ABS_X, rx);
        ev_raw(ui, EV_ABS, ABS_Y, ry);
    }
    if (what != TOUCH_MOVE) {
        fingers += what == TOUCH_DOWN ? 1 : -1;
        ev_raw(ui, EV_KEY, BTN_TOUCH, fingers > 0);
        ev_raw(ui, EV_KEY, BTN_TOOL_FINGER, fingers > 0);
    }
    ev_raw(ui, EV_SYN, SYN_REPORT, 0);
}

/* ---- the swipes ---- */

#define LANDSCAPE_BOOST(d, land) ((land) ? (d) * 5 / 4 : (d))   /* 25% more: felt too short next to portrait */

typedef struct { int x0, y0, x1, y1; } line_t;

/* A straight swipe through the middle of the screen. */
static line_t swipe_line(int dir, int rot, int len_x, int len_y) {
    int w = rot & 1 ? SCREEN_H : SCREEN_W, h = rot & 1 ? SCREEN_W : SCREEN_H;
    int x = dir == LEFT ? -(len_x / 2) : dir == RIGHT ? len_x / 2 : 0;
    int y = dir == UP ? -(len_y / 2) : dir == DOWN ? len_y / 2 : 0;
    return (line_t){ CLAMP(w / 2 - x, w - 1), CLAMP(h / 2 - y, h - 1), CLAMP(w / 2 + x, w - 1), CLAMP(h / 2 + y, h - 1) };
}

/* Alt and Touch swipe: 1/12 of the screen per multiplier unit. */
static line_t plain_swipe_line(int dir, int rot, int amount) {
    int w = rot & 1 ? SCREEN_H : SCREEN_W, h = rot & 1 ? SCREEN_W : SCREEN_H;
    return swipe_line(dir, rot, LANDSCAPE_BOOST(amount * w / 12, rot & 1), LANDSCAPE_BOOST(amount * h / 12, rot & 1));
}

/* "alt_swipe": the swipe through Android's `input touchscreen swipe` command.
   Slow and heavy (it starts a Java VM per swipe, ~0.9 s on an older phone), but
   uses no virtual device: the fallback if the virtual touchscreen misbehaves. */
static void do_input_swipe(int rot, int dir, int amount, int duration_ms) {
    line_t l = plain_swipe_line(dir, rot, amount);
    char cmd[160];
    snprintf(cmd, sizeof(cmd), "input touchscreen swipe %d %d %d %d %d", l.x0, l.y0, l.x1, l.y1, duration_ms);
    system(cmd);
}

/* "swipe" (Touch swipe) to the left or right: a straight swipe at constant speed. */
static void do_uinput_swipe(int ui, int rot, int dir, int amount, int duration_ms) {
    if (ui < 0) return;
    line_t l = plain_swipe_line(dir, rot, amount);
    if (duration_ms < 10) duration_ms = 10;
    int steps = duration_ms / 8; if (steps < 2) steps = 2;
    for (int i = 0; i <= steps; i++) {
        touch(ui, i ? TOUCH_MOVE : TOUCH_DOWN, 0, rot, l.x0 + (l.x1 - l.x0) * i / steps, l.y0 + (l.y1 - l.y0) * i / steps);
        if (i < steps) usleep(duration_ms * 1000 / steps);
    }
    touch(ui, TOUCH_UP, 0, rot, 0, 0);
}

static long now_us(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000L + ts.tv_nsec / 1000;
}

/* "ring_swipe": a quick flick like the ring's own gesture.
   The JX-11 (itself a tiny touchscreen) sends a short accelerating flick: slow
   at first, then one big jump, ~50 ms. Replaying that exactly was erratic once
   scaled down, because Android's fling-velocity fit swings wildly on a single
   jump. So this is a smooth curve (distance ~ t^2) sampled every 8 ms (4 or 2
   ms measured no steadier).
   Length: multiplier x 1/24 of the long screen side, half of that in landscape,
   where the visible page is much shorter. One setting then suits both.
   Direction as with the bare ring: the finger on screen moves the way it
   moved on the ring, so opposite to the other swipes. */
static void do_ring_swipe(int ui, int rot, int dir, int amount, int duration_ms) {
    if (ui < 0) return;
    int len = amount * (SCREEN_W > SCREEN_H ? SCREEN_W : SCREEN_H) / 24;
    if (rot & 1) len /= 2;
    line_t l = swipe_line(dir, rot, -len, -len);

    if (duration_ms < 16) duration_ms = 16;
    int n = duration_ms / 8 + 1;
    long t0 = now_us();
    for (int i = 0; i < n; i++) {
        long wait = t0 + (long)i * duration_ms * 1000 / (n - 1) - now_us();
        if (wait > 0) usleep(wait);              /* fixed schedule: no drift */
        long f = (long)i * i * 1000 / ((long)(n - 1) * (n - 1));   /* permille, t^2 */
        touch(ui, i ? TOUCH_MOVE : TOUCH_DOWN, 0, rot, l.x0 + (int)((l.x1 - l.x0) * f / 1000), l.y0 + (int)((l.y1 - l.y0) * f / 1000));
    }
    usleep(2000);                                /* lift right away: a pause reads as "stopped" */
    touch(ui, TOUCH_UP, 0, rot, 0, 0);
}

/* "swipe" (Touch swipe) up or down: see glide.h */
static int g_glide_ui = -1;

static void glide_touch(int what, int slot, int rot, int axis, int pos) {
    int across = (axis == (rot & 1) ? SCREEN_H : SCREEN_W) / 2;   /* middle of the other axis */
    touch(g_glide_ui, what, slot, rot, axis ? across : pos, axis ? pos : across);
}

/* One ring flick; same direction and length per multiplier as do_uinput_swipe. */
static void do_glide_swipe(int ui, int rot, int dir, int amount, int duration_ms) {
    if (ui < 0) return;
    g_glide_ui = ui;
    int axis = dir == UP || dir == DOWN;
    int size = (axis != (rot & 1)) ? SCREEN_H : SCREEN_W;
    int dist = LANDSCAPE_BOOST((amount * size) / 12, rot & 1);
    if (dir == UP || dir == LEFT) dist = -dist;
    glide_add(now_us(), rot, axis, size, SCREEN_W > SCREEN_H ? SCREEN_W : SCREEN_H, dist, duration_ms);
}

static void destroy_uinput(int *ui) {
    if (*ui >= 0) { ioctl(*ui, UI_DEV_DESTROY, 0); close(*ui); *ui = -1; }
}

static volatile sig_atomic_t g_reload = 0, g_quit = 0;
static void on_signal(int sig) { if (sig == SIGHUP) g_reload = 1; else g_quit = 1; }

/* Signals are blocked except while waiting here. Otherwise one that arrives
   between checking g_quit/g_reload and blocking is lost until the next event:
   a daemon stopped just after the ring disconnected only quit once the ring
   came back (seen). us < 0 = wait forever. Returns > 0 if fd is readable. */
static sigset_t g_wait_mask;
static int wait_readable(int fd, long us) {
    struct pollfd p = { .fd = fd, .events = POLLIN };
    struct timespec ts = { us / 1000000, us % 1000000 * 1000 };
    return ppoll(&p, 1, us < 0 ? NULL : &ts, &g_wait_mask);
}

/* Single instance across root and shell: abstract unix socket, released
   automatically by the kernel when the process dies. */
static int take_instance_lock(void) {
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0) return -1;
    struct sockaddr_un a; memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    const char *nm = "ring_mapper.lock";
    memcpy(a.sun_path + 1, nm, strlen(nm));      /* sun_path[0] = 0 -> abstract namespace */
    if (bind(s, (struct sockaddr *)&a, sizeof(sa_family_t) + 1 + strlen(nm)) < 0) { close(s); return -1; }
    return s;
}

/* Block (0% CPU) until something changes in /dev/input, or a signal arrives.
   Then, if the ring is what appeared, return as soon as it can be opened.
   Android opens a new input device right away too, and every ring touch
   before our grab reaches it at x=0 (the ring sends no X): the screen edge, a
   back gesture with gesture navigation. A fixed 300 ms wait here let the first
   swipe after the ring woke up leak through (measured). As shell the node may
   still be root-only until ueventd fixes owner and SELinux label, so poll. */
static void wait_for_input_change(const char *name) {
    int in = inotify_init1(IN_CLOEXEC);
    if (in < 0) { sleep(5); return; }
    if (inotify_add_watch(in, "/dev/input", IN_CREATE | IN_ATTRIB) < 0) { close(in); sleep(5); return; }
    char path[64];
    if (find_device(name, path) < 0)             /* appeared before the watch? */
        wait_readable(in, -1);                   /* returns on event or signal */
    close(in);
    for (int i = 0; i < 200 && !g_quit && !g_reload; i++) {   /* up to 1 s */
        if (find_device(name, path) == 0) return;
        wait_readable(-1, 5000);               /* sleep, but let signals in */
    }
}

static void usage(void) {
    fprintf(stderr,
        "usage: ring_mapper [-d] [-l logfile] [config]\n"
        "       ring_mapper --list          list input devices (path<TAB>name)\n"
        "  -d   detach: run in background in its own session\n"
        "  signals: SIGHUP = reload config, SIGTERM = quit\n"
        "  exit codes: 1 config unreadable, 4 already running\n");
}

int main(int argc, char **argv) {
    const char *config_path = CONFIG_PATH, *log_path = NULL;
    int detach = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--list")) { list_devices(); return 0; }
        else if (!strcmp(argv[i], "-d")) detach = 1;
        else if (!strcmp(argv[i], "-l") && i + 1 < argc) log_path = argv[++i];
        else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) { usage(); return 0; }
        else config_path = argv[i];
    }

    config_t cfg;
    if (load_config(&cfg, config_path) < 0) { fprintf(stderr, "ring_mapper: cannot read config %s\n", config_path); return 1; }

    int lock = take_instance_lock();
    if (lock < 0) { fprintf(stderr, "ring_mapper: already running\n"); return 4; }

    if (detach) {
        pid_t pid = fork();
        if (pid < 0) return 5;
        if (pid > 0) _exit(0);                   /* caller returns immediately */
        setsid();
        signal(SIGHUP, SIG_IGN);
        if (fork() > 0) _exit(0);                /* not a session leader -> no controlling tty */
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) {
            dup2(nul, 0);
            if (!log_path) { dup2(nul, 1); dup2(nul, 2); }
            if (nul > 2) close(nul);
        }
        chdir("/");
    }
    if (log_path) {
        int lf = open(log_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (lf >= 0) { dup2(lf, 1); dup2(lf, 2); close(lf); }
    }
    setvbuf(stdout, NULL, _IOLBF, 0);
    setvbuf(stderr, NULL, _IOLBF, 0);

    /* no SA_RESTART: waiting returns EINTR so we can reload/quit */
    struct sigaction sa; memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
    sigset_t block;
    sigemptyset(&block);
    sigaddset(&block, SIGHUP); sigaddset(&block, SIGTERM); sigaddset(&block, SIGINT);
    sigprocmask(SIG_BLOCK, &block, &g_wait_mask);
    sigdelset(&g_wait_mask, SIGHUP); sigdelset(&g_wait_mask, SIGTERM); sigdelset(&g_wait_mask, SIGINT);

    detect_screen_size();
    fprintf(stderr, "ring_mapper: started (pid %d, uid %d, config %s)\n", getpid(), getuid(), config_path);

    int ui_wheel = -1, ui_keys = -1, ui_touch = -1, last_rot = -1;
    int need_setup = 1, waiting_logged = 0;

    while (!g_quit) {
        if (g_reload) {
            g_reload = 0;
            if (load_config(&cfg, config_path) < 0) fprintf(stderr, "ring_mapper: reload failed, keeping old config\n");
            else fprintf(stderr, "ring_mapper: config reloaded\n");
            destroy_uinput(&ui_wheel);
            destroy_uinput(&ui_keys);
            destroy_uinput(&ui_touch);
            need_setup = 1;
        }
        if (need_setup) {
            if (uses(&cfg, is_scroll)) {
                ui_wheel = setup_wheel();
                if (ui_wheel >= 0) {
                    usleep(300000);              /* let Android register the device */
                    push_cursor_right(ui_wheel, 40);
                } else fprintf(stderr, "ring_mapper: cannot create scroll device: %s\n", strerror(errno));
            }
            if (uses(&cfg, linux_key_for)) {
                ui_keys = setup_keys();
                if (ui_keys < 0) fprintf(stderr, "ring_mapper: cannot create key device: %s\n", strerror(errno));
            }
            if (uses(&cfg, is_touch)) {
                ui_touch = setup_touch();
                if (ui_touch < 0) fprintf(stderr, "ring_mapper: cannot create touch device: %s\n", strerror(errno));
            }
            need_setup = 0;
        }

        char dev_path[64];
        if (find_device(cfg.name, dev_path) < 0) {
            if (!waiting_logged) { fprintf(stderr, "ring_mapper: waiting for \"%s\"\n", cfg.name); waiting_logged = 1; }
            wait_for_input_change(cfg.name);
            continue;
        }
        waiting_logged = 0;

        int fd = open(dev_path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            fprintf(stderr, "ring_mapper: cannot open %s: %s\n", dev_path, strerror(errno));
            wait_for_input_change(cfg.name);
            continue;
        }
        if (ioctl(fd, EVIOCGRAB, 1) < 0)
            fprintf(stderr, "ring_mapper: warning: cannot grab %s: %s\n", dev_path, strerror(errno));
        fprintf(stderr, "ring_mapper: connected %s\n", dev_path);

        int start_x = -1, last_x = -1, start_y = -1, last_y = -1;
        struct input_event ev;
        for (;;) {
            long wait = -1;
            if (glide.active) {                  /* keep the finger moving between ring events */
                wait = glide.last_step + GLIDE_FRAME_US - now_us();
                if (wait < 0) wait = 0;
            }
            int r = wait_readable(fd, wait);
            glide_step(now_us());
            if (g_quit || g_reload) break;
            if (r <= 0) continue;
            if (glide.active) glide_keep(now_us());
            ssize_t n = read(fd, &ev, sizeof(ev));
            if (n != (ssize_t)sizeof(ev)) {
                if (n < 0 && errno == EINTR && !g_quit && !g_reload) continue;
                break;                           /* ENODEV = ring gone, or reload/quit */
            }
            if (ui_touch >= 0 && !glide.active && (ev.type == EV_ABS || (ev.type == EV_KEY && ev.code == BTN_TOUCH && ev.value)))
                rotation_prefetch();             /* finger down: look up rotation meanwhile */
            if (ev.type == EV_ABS && (ev.code == ABS_X || ev.code == ABS_MT_POSITION_X)) {
                last_x = ev.value; if (start_x < 0) start_x = last_x;
            } else if (ev.type == EV_ABS && (ev.code == ABS_Y || ev.code == ABS_MT_POSITION_Y)) {
                last_y = ev.value; if (start_y < 0) start_y = last_y;
            } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH && ev.value == 0) {
                int dx = (start_x >= 0) ? last_x - start_x : 0;
                int dy = (start_y >= 0) ? last_y - start_y : 0;
                int dir = -1;
                if (abs(dy) > abs(dx) && abs(dy) > 30) dir = dy > 0 ? UP : DOWN;
                else if (abs(dx) > 30)                 dir = dx > 0 ? LEFT : RIGHT;
                if (dir >= 0) {
                    const char *action = cfg.action[dir];
                    int mult = cfg.mult[dir], ms = cfg.swipe_duration_ms;
                    /* sideways it doesn't glide: a finger resting on a list row can count as a long-press */
                    int glides = !strcmp(action, "swipe") && (dir == UP || dir == DOWN);
                    if (!glides) glide_end(now_us());        /* one finger at a time */
                    if (is_touch(action) || !strcmp(action, "alt_swipe")) {
                        /* the lookup takes a while: a running glide keeps its rotation */
                        int rot = glide.active ? glide.rot : rotation_read();
                        if (rot != last_rot) { fprintf(stderr, "ring_mapper: %s, rotation %d\n", action, rot * 90); last_rot = rot; }
                        if (glides)                             do_glide_swipe(ui_touch, rot, dir, mult, ms);
                        else if (!strcmp(action, "swipe"))      do_uinput_swipe(ui_touch, rot, dir, mult, ms);
                        else if (!strcmp(action, "ring_swipe")) do_ring_swipe(ui_touch, rot, dir, mult, ms);
                        else                                    do_input_swipe(rot, dir, mult, ms);
                    } else {
                        for (int i = 0; i < mult; i++) do_action(ui_wheel, ui_keys, action);
                    }
                }
                rotation_drop();                 /* no-op if a swipe already read it */
                start_x = last_x = start_y = last_y = -1;
            }
        }
        glide_end(now_us());                     /* never leave the finger down */
        rotation_drop();
        ioctl(fd, EVIOCGRAB, 0);
        close(fd);
        if (!g_quit && !g_reload) fprintf(stderr, "ring_mapper: disconnected, waiting\n");
    }

    destroy_uinput(&ui_wheel);
    destroy_uinput(&ui_keys);
    destroy_uinput(&ui_touch);
    close(lock);
    fprintf(stderr, "ring_mapper: stopped\n");
    return 0;
}
