/*
 * beryl-osk-trigger: Manage Buffyboard (TTY on-screen keyboard) UX:
 *   - Hardware Volume Up key (KEY_VOLUMEUP) -> toggle on/off
 *   - Two-finger vertical swipe on touchscreen:
 *       swipe up   -> show (beryl-osk on)
 *       swipe down -> hide (beryl-osk off)
 *   - Framebuffer sentinel watcher: when buffyboard is running and fbcon
 *     wipes the bottom keyboard region (e.g. `clear` / ESC[3J / agetty),
 *     automatically send SIGUSR1 to buffyboard to redraw within ~60ms.
 *
 * Opens input devices and /dev/fb0 read-only (no EVIOCGRAB).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_DEVS          16
#define MAX_SLOTS         10
#define SWIPE_MIN_DY      180
#define DEBOUNCE_MS       350
#define WATCH_POLL_MS     60
#define IDLE_POLL_MS      1500
#define REDRAW_COOLDOWN   200

enum dev_kind {
    DEV_KEYS  = 1,
    DEV_TOUCH = 2,
};

struct input_dev {
    int fd;
    enum dev_kind kind;
    char path[300];
    char name[128];
};

struct touch_slot {
    bool active;
    int32_t x, y;
    int32_t start_x, start_y;
    bool has_x, has_y;
};

struct fb_watch {
    int fd;
    uint8_t *map;
    size_t map_len;
    uint32_t xres;
    uint32_t yres;
    uint32_t stride;
    uint32_t bpp;
};

static volatile sig_atomic_t keep_running = 1;

static void handle_sig(int sig)
{
    (void)sig;
    keep_running = 0;
}

static uint64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static bool test_bit(const unsigned long *bits, int bit)
{
    return (bits[bit / (8 * sizeof(unsigned long))] >>
            (bit % (8 * sizeof(unsigned long)))) & 1UL;
}

static pid_t find_buffyboard_pid(void)
{
    DIR *dir = opendir("/proc");
    if (!dir)
        return -1;

    pid_t found = -1;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (!isdigit((unsigned char)ent->d_name[0]))
            continue;
        char path[300];
        snprintf(path, sizeof(path), "/proc/%s/comm", ent->d_name);
        FILE *f = fopen(path, "r");
        if (!f)
            continue;
        char comm[64] = {0};
        if (fgets(comm, sizeof(comm), f) != NULL) {
            comm[strcspn(comm, "\r\n")] = '\0';
            if (strcmp(comm, "buffyboard") == 0) {
                found = (pid_t)atoi(ent->d_name);
                fclose(f);
                break;
            }
        }
        fclose(f);
    }
    closedir(dir);
    return found;
}

static bool tty_is_text_mode(void)
{
    int fd = open("/dev/tty0", O_RDONLY | O_NOCTTY | O_CLOEXEC);
    if (fd < 0)
        return false;
    int mode = -1;
    int r = ioctl(fd, KDGETMODE, &mode);
    close(fd);
    return r == 0 && mode == KD_TEXT;
}

static void fb_watch_init(struct fb_watch *fw)
{
    memset(fw, 0, sizeof(*fw));
    fw->fd = open("/dev/fb0", O_RDONLY | O_CLOEXEC);
    if (fw->fd < 0)
        return;

    struct fb_var_screeninfo vinfo;
    struct fb_fix_screeninfo finfo;
    if (ioctl(fw->fd, FBIOGET_VSCREENINFO, &vinfo) < 0 ||
        ioctl(fw->fd, FBIOGET_FSCREENINFO, &finfo) < 0 ||
        vinfo.bits_per_pixel != 32 ||
        finfo.smem_len == 0 || finfo.line_length == 0) {
        close(fw->fd);
        fw->fd = -1;
        return;
    }

    uint8_t *m = mmap(NULL, finfo.smem_len, PROT_READ, MAP_SHARED, fw->fd, 0);
    if (m == MAP_FAILED) {
        close(fw->fd);
        fw->fd = -1;
        return;
    }

    fw->map = m;
    fw->map_len = finfo.smem_len;
    fw->xres = vinfo.xres;
    fw->yres = vinfo.yres;
    fw->stride = finfo.line_length;
    fw->bpp = vinfo.bits_per_pixel;
}

static void fb_watch_close(struct fb_watch *fw)
{
    if (fw->map && fw->map != MAP_FAILED)
        munmap(fw->map, fw->map_len);
    if (fw->fd >= 0)
        close(fw->fd);
    fw->map = NULL;
    fw->fd = -1;
}

static uint32_t fb_read_px(const struct fb_watch *fw, uint32_t x, uint32_t y)
{
    size_t off = (size_t)y * fw->stride + (size_t)x * 4;
    if (off + 4 > fw->map_len)
        return 1;
    uint32_t px = 0;
    memcpy(&px, fw->map + off, 4);
    return px;
}

/*
 * Return true if the bottom keyboard region appears wiped to pure black
 * (e.g. by `clear` / ESC[3J / fbcon_clear_margins).
 */
static bool fb_keyboard_area_wiped(const struct fb_watch *fw)
{
    if (!fw->map || fw->xres < 40 || fw->yres < 40)
        return false;

    uint32_t kb_h = (fw->yres > fw->xres) ? (fw->yres / 3) : (fw->yres / 2);
    uint32_t y_top = fw->yres - kb_h + 5;
    uint32_t y_bot = fw->yres - 5;

    uint32_t p1 = fb_read_px(fw, 10, y_top);
    uint32_t p2 = fb_read_px(fw, fw->xres / 2, y_top);
    uint32_t p3 = fb_read_px(fw, fw->xres - 10, y_top);
    uint32_t p4 = fb_read_px(fw, 10, y_bot);
    uint32_t p5 = fb_read_px(fw, fw->xres - 10, y_bot);

    return p1 == 0 && p2 == 0 && p3 == 0 && p4 == 0 && p5 == 0;
}

static void run_osk_cmd(const char *arg, uint64_t *last_ms)
{
    uint64_t t = now_ms();
    if (t - *last_ms < DEBOUNCE_MS)
        return;
    *last_ms = t;

    pid_t pid = fork();
    if (pid == 0) {
        execl("/usr/local/sbin/beryl-osk", "beryl-osk", arg, (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        int status = 0;
        waitpid(pid, &status, 0);
    }
}

static int open_devices(struct input_dev *devs, int max_devs)
{
    DIR *dir = opendir("/dev/input");
    if (!dir) {
        perror("opendir /dev/input");
        return 0;
    }

    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL && count < max_devs) {
        if (strncmp(ent->d_name, "event", 5) != 0)
            continue;

        char path[300];
        snprintf(path, sizeof(path), "/dev/input/%s", ent->d_name);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0)
            continue;

        unsigned long ev_bits[(EV_MAX / (8 * sizeof(unsigned long))) + 1] = {0};
        if (ioctl(fd, EVIOCGBIT(0, sizeof(ev_bits)), ev_bits) < 0) {
            close(fd);
            continue;
        }

        char name[128] = "unknown";
        ioctl(fd, EVIOCGNAME(sizeof(name)), name);

        /* Skip virtual uinput keyboards created by buffyboard itself */
        if (strstr(name, "buffyboard") != NULL) {
            close(fd);
            continue;
        }

        enum dev_kind kind = 0;
        if (test_bit(ev_bits, EV_KEY)) {
            unsigned long key_bits[(KEY_MAX / (8 * sizeof(unsigned long))) + 1] = {0};
            if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(key_bits)), key_bits) >= 0) {
                if (test_bit(key_bits, KEY_VOLUMEUP))
                    kind = DEV_KEYS;
            }
        }
        if (kind == 0 && test_bit(ev_bits, EV_ABS)) {
            unsigned long abs_bits[(ABS_MAX / (8 * sizeof(unsigned long))) + 1] = {0};
            if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(abs_bits)), abs_bits) >= 0) {
                if (test_bit(abs_bits, ABS_MT_POSITION_Y))
                    kind = DEV_TOUCH;
            }
        }

        if (kind == 0) {
            close(fd);
            continue;
        }

        devs[count].fd = fd;
        devs[count].kind = kind;
        snprintf(devs[count].path, sizeof(devs[count].path), "%s", path);
        snprintf(devs[count].name, sizeof(devs[count].name), "%s", name);
        fprintf(stderr, "beryl-osk-trigger: watching %s (%s) [%s]\n",
                path, name, kind == DEV_KEYS ? "keys" : "touch");
        count++;
    }

    closedir(dir);
    return count;
}

int main(void)
{
    signal(SIGINT, handle_sig);
    signal(SIGTERM, handle_sig);

    struct input_dev devs[MAX_DEVS];
    int ndevs = 0;

    /* Wait briefly at early boot for mt6363-pmic-keys / touch to appear */
    for (int tries = 0; tries < 20 && keep_running; tries++) {
        ndevs = open_devices(devs, MAX_DEVS);
        bool have_keys = false, have_touch = false;
        for (int i = 0; i < ndevs; i++) {
            if (devs[i].kind == DEV_KEYS)  have_keys = true;
            if (devs[i].kind == DEV_TOUCH) have_touch = true;
        }
        if (have_keys && have_touch)
            break;
        if (tries < 19) {
            for (int i = 0; i < ndevs; i++)
                close(devs[i].fd);
            ndevs = 0;
            usleep(500000);
        }
    }

    if (ndevs == 0) {
        fprintf(stderr, "beryl-osk-trigger: no matching input devices found\n");
        return 1;
    }

    struct fb_watch fw;
    fb_watch_init(&fw);

    struct pollfd pfds[MAX_DEVS];
    for (int i = 0; i < ndevs; i++) {
        pfds[i].fd = devs[i].fd;
        pfds[i].events = POLLIN;
    }

    struct touch_slot slots[MAX_SLOTS];
    memset(slots, 0, sizeof(slots));
    int cur_slot = 0;
    bool two_finger_armed = false;
    bool gesture_fired = false;
    uint64_t last_trigger_ms = 0;
    uint64_t last_redraw_ms = 0;
    uint64_t last_pid_scan_ms = 0;
    pid_t bb_pid = find_buffyboard_pid();

    while (keep_running) {
        if (bb_pid > 0 && kill(bb_pid, 0) != 0)
            bb_pid = -1;

        uint64_t now = now_ms();
        if (bb_pid <= 0 && now - last_pid_scan_ms >= IDLE_POLL_MS) {
            bb_pid = find_buffyboard_pid();
            last_pid_scan_ms = now;
        }

        int timeout_ms = (bb_pid > 0 && fw.map != NULL) ? WATCH_POLL_MS : IDLE_POLL_MS;
        int r = poll(pfds, ndevs, timeout_ms);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            perror("poll");
            break;
        }

        for (int i = 0; i < ndevs && r > 0; i++) {
            if (!(pfds[i].revents & POLLIN))
                continue;

            struct input_event ev;
            while (read(devs[i].fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                if (devs[i].kind == DEV_KEYS) {
                    if (ev.type == EV_KEY && ev.code == KEY_VOLUMEUP && ev.value == 1) {
                        fprintf(stderr, "beryl-osk-trigger: VOL-UP -> toggle\n");
                        run_osk_cmd("toggle", &last_trigger_ms);
                        bb_pid = find_buffyboard_pid();
                    }
                    continue;
                }

                /* Multi-touch protocol B gesture tracking */
                if (ev.type == EV_ABS) {
                    switch (ev.code) {
                    case ABS_MT_SLOT:
                        if (ev.value >= 0 && ev.value < MAX_SLOTS)
                            cur_slot = ev.value;
                        break;
                    case ABS_MT_TRACKING_ID:
                        if (ev.value >= 0) {
                            slots[cur_slot].active = true;
                            slots[cur_slot].has_x = false;
                            slots[cur_slot].has_y = false;
                        } else {
                            slots[cur_slot].active = false;
                            slots[cur_slot].has_x = false;
                            slots[cur_slot].has_y = false;
                        }
                        break;
                    case ABS_MT_POSITION_X:
                        slots[cur_slot].x = ev.value;
                        if (!slots[cur_slot].has_x) {
                            slots[cur_slot].start_x = ev.value;
                            slots[cur_slot].has_x = true;
                        }
                        break;
                    case ABS_MT_POSITION_Y:
                        slots[cur_slot].y = ev.value;
                        if (!slots[cur_slot].has_y) {
                            slots[cur_slot].start_y = ev.value;
                            slots[cur_slot].has_y = true;
                        }
                        break;
                    default:
                        break;
                    }
                } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                    int active_idx[2];
                    int active_cnt = 0;
                    for (int s = 0; s < MAX_SLOTS; s++) {
                        if (slots[s].active) {
                            if (active_cnt < 2)
                                active_idx[active_cnt] = s;
                            active_cnt++;
                        }
                    }

                    if (active_cnt == 0) {
                        two_finger_armed = false;
                        gesture_fired = false;
                    } else if (active_cnt == 2 && !gesture_fired) {
                        struct touch_slot *a = &slots[active_idx[0]];
                        struct touch_slot *b = &slots[active_idx[1]];
                        if (a->has_x && a->has_y && b->has_x && b->has_y) {
                            if (!two_finger_armed) {
                                a->start_x = a->x; a->start_y = a->y;
                                b->start_x = b->x; b->start_y = b->y;
                                two_finger_armed = true;
                            } else {
                                int32_t dya = a->y - a->start_y;
                                int32_t dyb = b->y - b->start_y;
                                int32_t dxa = abs(a->x - a->start_x);
                                int32_t dxb = abs(b->x - b->start_x);

                                if (dya < -SWIPE_MIN_DY && dyb < -SWIPE_MIN_DY &&
                                    abs(dya) > dxa * 2 && abs(dyb) > dxb * 2) {
                                    gesture_fired = true;
                                    fprintf(stderr, "beryl-osk-trigger: 2-finger swipe UP -> on\n");
                                    run_osk_cmd("on", &last_trigger_ms);
                                    bb_pid = find_buffyboard_pid();
                                } else if (dya > SWIPE_MIN_DY && dyb > SWIPE_MIN_DY &&
                                           dya > dxa * 2 && dyb > dxb * 2) {
                                    gesture_fired = true;
                                    fprintf(stderr, "beryl-osk-trigger: 2-finger swipe DOWN -> off\n");
                                    run_osk_cmd("off", &last_trigger_ms);
                                    bb_pid = find_buffyboard_pid();
                                }
                            }
                        }
                    } else if (active_cnt > 2) {
                        two_finger_armed = false;
                    }
                }
            }
        }

        /* Auto-redraw Buffyboard if `clear` / ESC[3J / fbcon wiped its fb0 area */
        if (bb_pid > 0 && fw.map != NULL) {
            uint64_t t = now_ms();
            if (t - last_redraw_ms >= REDRAW_COOLDOWN &&
                fb_keyboard_area_wiped(&fw) &&
                tty_is_text_mode()) {
                if (kill(bb_pid, SIGUSR1) == 0) {
                    last_redraw_ms = t;
                } else {
                    bb_pid = -1;
                }
            }
        }
    }

    fb_watch_close(&fw);
    for (int i = 0; i < ndevs; i++)
        close(devs[i].fd);
    return 0;
}
