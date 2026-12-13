/*
 * beryl-sensors: Real-time terminal Bubble Level, Compass & Sensor HUD
 * for Xiaomi Redmi Note 14 5G (beryl) mainline Linux.
 *
 * Reads standard IIO sysfs devices exposed by beryl_sensorhub:
 *   - beryl-accel : Pitch / Roll / Bubble level / Orientation
 *   - beryl-mag   : Tilt-compensated magnetic compass & raw vector
 *   - beryl-gyro  : Angular velocity (deg/s) & peak rate
 *   - beryl-als   : Ambient light level + meter bar
 *
 * Pure ASCII + 16-color ANSI so it renders cleanly on both fbcon (tty1)
 * and SSH terminals without external libraries or UTF-8 font dependencies.
 *
 * Usage:
 *   beryl-sensors           Interactive 20 Hz HUD (q: quit, z: tare, r: reset, space: pause)
 *   beryl-sensors --once    Render a single frame and exit
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define FPS_MS        50  /* 20 Hz */
#define LEVEL_W       25
#define LEVEL_H       11
#define COMPASS_W     25
#define COMPASS_H     11

/* ANSI colors */
#define RST   "\033[0m"
#define BOLD  "\033[1m"
#define DIM   "\033[2m"
#define RED   "\033[1;31m"
#define GRN   "\033[1;32m"
#define YLW   "\033[1;33m"
#define BLU   "\033[1;34m"
#define CYN   "\033[1;36m"
#define WHT   "\033[1;37m"

struct sensor_paths {
    char accel[128];
    char gyro[128];
    char mag[128];
    char als[128];
    double accel_scale;
    double gyro_scale;
    double mag_scale;
    double rot_scale;
    double als_scale;
};

struct sensor_data {
    bool has_accel, has_gyro, has_mag, has_rot, has_als;
    double ax, ay, az;        /* m/s^2 */
    double gx, gy, gz;        /* deg/s */
    double mx, my, mz;        /* scaled mag */
    double heading_deg;       /* 0..360 clockwise from N */
    double als;
};

static volatile sig_atomic_t keep_running = 1;
static struct termios orig_termios;
static bool term_raw = false;

static void handle_sig(int sig)
{
    (void)sig;
    keep_running = 0;
}

static void restore_term(void)
{
    if (term_raw) {
        tcsetattr(STDIN_FILENO, TCSANOW, &orig_termios);
        term_raw = false;
    }
    /* Show cursor & reset colors */
    const char *cleanup = "\033[?25h" RST "\n";
    ssize_t unused = write(STDOUT_FILENO, cleanup, strlen(cleanup));
    (void)unused;
}

static void enter_raw_term(void)
{
    if (!isatty(STDIN_FILENO))
        return;
    if (tcgetattr(STDIN_FILENO, &orig_termios) == 0) {
        struct termios raw = orig_termios;
        raw.c_lflag &= ~(ICANON | ECHO);
        raw.c_cc[VMIN] = 0;
        raw.c_cc[VTIME] = 0;
        if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0)
            term_raw = true;
    }
}

static bool read_double_file(const char *dir, const char *file, double *out)
{
    if (!dir[0])
        return false;
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", dir, file);
    FILE *f = fopen(path, "r");
    if (!f)
        return false;
    char buf[64];
    bool ok = false;
    if (fgets(buf, sizeof(buf), f) != NULL) {
        char *end = NULL;
        double v = strtod(buf, &end);
        if (end != buf) {
            *out = v;
            ok = true;
        }
    }
    fclose(f);
    return ok;
}

static void discover_sensors(struct sensor_paths *sp)
{
    memset(sp, 0, sizeof(*sp));
    sp->accel_scale = 0.001;
    sp->gyro_scale  = 0.000001;
    sp->mag_scale   = 0.001;
    sp->rot_scale   = 0.000174533;
    sp->als_scale   = 1.0;

    DIR *dir = opendir("/sys/bus/iio/devices");
    if (!dir)
        return;

    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strncmp(ent->d_name, "iio:device", 10) != 0)
            continue;
        char dpath[128];
        snprintf(dpath, sizeof(dpath), "/sys/bus/iio/devices/%.32s", ent->d_name);
        char npath[160];
        snprintf(npath, sizeof(npath), "%s/name", dpath);
        FILE *f = fopen(npath, "r");
        if (!f)
            continue;
        char name[64] = {0};
        if (fgets(name, sizeof(name), f) != NULL) {
            name[strcspn(name, "\r\n")] = '\0';
            if (strcmp(name, "beryl-accel") == 0) {
                snprintf(sp->accel, sizeof(sp->accel), "%s", dpath);
                read_double_file(dpath, "in_accel_scale", &sp->accel_scale);
            } else if (strcmp(name, "beryl-gyro") == 0) {
                snprintf(sp->gyro, sizeof(sp->gyro), "%s", dpath);
                read_double_file(dpath, "in_anglvel_scale", &sp->gyro_scale);
            } else if (strcmp(name, "beryl-mag") == 0) {
                snprintf(sp->mag, sizeof(sp->mag), "%s", dpath);
                read_double_file(dpath, "in_magn_scale", &sp->mag_scale);
                read_double_file(dpath, "in_rot_scale", &sp->rot_scale);
            } else if (strcmp(name, "beryl-als") == 0) {
                snprintf(sp->als, sizeof(sp->als), "%s", dpath);
                read_double_file(dpath, "in_illuminance_scale", &sp->als_scale);
            }
        }
        fclose(f);
    }
    closedir(dir);
}

static void read_sensors(const struct sensor_paths *sp, struct sensor_data *sd)
{
    memset(sd, 0, sizeof(*sd));
    double rx, ry, rz, r;

    if (read_double_file(sp->accel, "in_accel_x_raw", &rx) &&
        read_double_file(sp->accel, "in_accel_y_raw", &ry) &&
        read_double_file(sp->accel, "in_accel_z_raw", &rz)) {
        sd->has_accel = true;
        sd->ax = rx * sp->accel_scale;
        sd->ay = ry * sp->accel_scale;
        sd->az = rz * sp->accel_scale;
    }

    if (read_double_file(sp->gyro, "in_anglvel_x_raw", &rx) &&
        read_double_file(sp->gyro, "in_anglvel_y_raw", &ry) &&
        read_double_file(sp->gyro, "in_anglvel_z_raw", &rz)) {
        sd->has_gyro = true;
        double to_deg = sp->gyro_scale * (180.0 / M_PI);
        sd->gx = rx * to_deg;
        sd->gy = ry * to_deg;
        sd->gz = rz * to_deg;
    }

    if (read_double_file(sp->mag, "in_magn_x_raw", &rx) &&
        read_double_file(sp->mag, "in_magn_y_raw", &ry) &&
        read_double_file(sp->mag, "in_magn_z_raw", &rz)) {
        sd->has_mag = true;
        sd->mx = rx * sp->mag_scale;
        sd->my = ry * sp->mag_scale;
        sd->mz = rz * sp->mag_scale;
    }

    if (read_double_file(sp->mag, "in_rot_from_north_magnetic_tilt_comp_raw", &r)) {
        sd->has_rot = true;
        double deg = r * sp->rot_scale * (180.0 / M_PI);
        deg = fmod(deg, 360.0);
        if (deg < 0.0)
            deg += 360.0;
        sd->heading_deg = deg;
    }

    if (read_double_file(sp->als, "in_illuminance_raw", &r)) {
        sd->has_als = true;
        sd->als = r * sp->als_scale;
    }
}

static const char *cardinal_16(double deg)
{
    static const char *names[16] = {
        "N  ", "NNE", "NE ", "ENE",
        "E  ", "ESE", "SE ", "SSE",
        "S  ", "SSW", "SW ", "WSW",
        "W  ", "WNW", "NW ", "NNW"
    };
    int idx = (int)floor((deg + 11.25) / 22.5) % 16;
    if (idx < 0)
        idx += 16;
    return names[idx];
}

static const char *orientation_label(double ax, double ay, double az)
{
    double absx = fabs(ax), absy = fabs(ay), absz = fabs(az);
    if (absz >= absx && absz >= absy) {
        if (absx < 0.35 && absy < 0.35 && az > 0)
            return "LEVEL (Face Up)";
        return az >= 0 ? "FACE UP" : "FACE DOWN";
    }
    if (absy >= absx)
        return ay >= 0 ? "PORTRAIT" : "PORTRAIT INV";
    return ax >= 0 ? "LANDSCAPE RIGHT" : "LANDSCAPE LEFT";
}

/* Colored canvas cell */
struct cell {
    char ch;
    const char *color;
};

static void draw_level_canvas(struct cell g[LEVEL_H][LEVEL_W],
                              double pitch_deg, double roll_deg, bool has_accel)
{
    int cx = LEVEL_W / 2; /* 12 */
    int cy = LEVEL_H / 2; /* 5  */

    for (int y = 0; y < LEVEL_H; y++) {
        for (int x = 0; x < LEVEL_W; x++) {
            g[y][x].ch = ' ';
            g[y][x].color = NULL;
        }
    }

    /* Outer frame */
    for (int x = 0; x < LEVEL_W; x++) {
        g[0][x]           = (struct cell){'-', DIM};
        g[LEVEL_H - 1][x] = (struct cell){'-', DIM};
    }
    for (int y = 0; y < LEVEL_H; y++) {
        g[y][0]           = (struct cell){'|', DIM};
        g[y][LEVEL_W - 1] = (struct cell){'|', DIM};
    }
    g[0][0]                     = (struct cell){'+', DIM};
    g[0][LEVEL_W - 1]           = (struct cell){'+', DIM};
    g[LEVEL_H - 1][0]           = (struct cell){'+', DIM};
    g[LEVEL_H - 1][LEVEL_W - 1] = (struct cell){'+', DIM};

    /* Crosshair */
    for (int x = 1; x < LEVEL_W - 1; x++)
        g[cy][x] = (struct cell){'-', DIM};
    for (int y = 1; y < LEVEL_H - 1; y++)
        g[y][cx] = (struct cell){'|', DIM};
    g[cy][cx] = (struct cell){'+', CYN};
    g[cy][cx - 1] = (struct cell){'(', CYN};
    g[cy][cx + 1] = (struct cell){')', CYN};

    if (!has_accel)
        return;

    /* Map +/- 45 deg across the reticle; bubble floats toward higher edge */
    double nx = roll_deg / 45.0;
    double ny = -pitch_deg / 45.0;
    if (nx < -1.0) nx = -1.0;
    if (nx >  1.0) nx =  1.0;
    if (ny < -1.0) ny = -1.0;
    if (ny >  1.0) ny =  1.0;

    int bx = cx + (int)llround(nx * (cx - 2));
    int by = cy + (int)llround(ny * (cy - 1));
    if (bx < 2) bx = 2;
    if (bx > LEVEL_W - 3) bx = LEVEL_W - 3;
    if (by < 1) by = 1;
    if (by > LEVEL_H - 2) by = LEVEL_H - 2;

    double tilt = hypot(pitch_deg, roll_deg);
    const char *bcol = (tilt <= 1.5) ? GRN : ((tilt <= 12.0) ? YLW : RED);

    g[by][bx - 1] = (struct cell){'(', bcol};
    g[by][bx]     = (struct cell){'O', bcol};
    g[by][bx + 1] = (struct cell){')', bcol};
}

static void draw_compass_canvas(struct cell g[COMPASS_H][COMPASS_W],
                                double heading_deg, bool has_rot)
{
    int cx = COMPASS_W / 2; /* 12 */
    int cy = COMPASS_H / 2; /* 5  */
    double rx = 10.5;       /* aspect ratio ~2:1 for terminal cells */
    double ry = 4.6;

    for (int y = 0; y < COMPASS_H; y++) {
        for (int x = 0; x < COMPASS_W; x++) {
            g[y][x].ch = ' ';
            g[y][x].color = NULL;
        }
    }

    /* Draw circular ring */
    for (int a = 0; a < 360; a += 5) {
        double rad = a * M_PI / 180.0;
        int x = cx + (int)llround(sin(rad) * rx);
        int y = cy - (int)llround(cos(rad) * ry);
        if (x >= 0 && x < COMPASS_W && y >= 0 && y < COMPASS_H)
            g[y][x] = (struct cell){'.', DIM};
    }

    /* Cardinal & intercardinal markers */
    g[0][cx]                 = (struct cell){'N', RED};
    g[COMPASS_H - 1][cx]     = (struct cell){'S', WHT};
    g[cy][COMPASS_W - 1]     = (struct cell){'E', WHT};
    g[cy][0]                 = (struct cell){'W', WHT};

    /* Subtle interior ticks */
    g[cy][cx] = (struct cell){'+', DIM};

    if (!has_rot)
        return;

    /* Draw heading needle from center toward current heading */
    double rad = heading_deg * M_PI / 180.0;
    double dx = sin(rad);
    double dy = -cos(rad);

    /* Tail (opposite side, dim) */
    for (int s = 1; s <= 2; s++) {
        double t = (double)s / 6.0;
        int x = cx - (int)llround(dx * rx * t);
        int y = cy - (int)llround(dy * ry * t);
        if (x > 0 && x < COMPASS_W - 1 && y > 0 && y < COMPASS_H - 1)
            g[y][x] = (struct cell){'.', DIM};
    }

    /* Main shaft */
    int last_x = cx, last_y = cy;
    char shaft_ch = '|';
    double adeg = fmod(heading_deg, 180.0);
    if (adeg < 22.5 || adeg >= 157.5)      shaft_ch = '|';
    else if (adeg < 67.5)                  shaft_ch = '/';
    else if (adeg < 112.5)                 shaft_ch = '-';
    else                                   shaft_ch = '\\';

    for (int s = 1; s <= 7; s++) {
        double t = (double)s / 8.5;
        int x = cx + (int)llround(dx * rx * t);
        int y = cy + (int)llround(dy * ry * t);
        if (x > 0 && x < COMPASS_W - 1 && y > 0 && y < COMPASS_H - 1) {
            g[y][x] = (struct cell){shaft_ch, CYN};
            last_x = x;
            last_y = y;
        }
    }

    /* Bright red tip at arrow end */
    char tip = '*';
    if (heading_deg >= 337.5 || heading_deg < 22.5)      tip = '^';
    else if (heading_deg >= 67.5 && heading_deg < 112.5) tip = '>';
    else if (heading_deg >= 157.5 && heading_deg < 202.5) tip = 'v';
    else if (heading_deg >= 247.5 && heading_deg < 292.5) tip = '<';
    g[last_y][last_x] = (struct cell){tip, RED};
    g[cy][cx] = (struct cell){'o', WHT};
}

static size_t append_row(char *buf, size_t pos, size_t cap,
                         const struct cell *row, int w)
{
    const char *cur_col = NULL;
    for (int x = 0; x < w; x++) {
        if (row[x].color != cur_col) {
            if (cur_col != NULL)
                pos += snprintf(buf + pos, cap - pos, "%s", RST);
            if (row[x].color != NULL)
                pos += snprintf(buf + pos, cap - pos, "%s", row[x].color);
            cur_col = row[x].color;
        }
        if (pos + 1 < cap)
            buf[pos++] = row[x].ch;
    }
    if (cur_col != NULL)
        pos += snprintf(buf + pos, cap - pos, "%s", RST);
    return pos;
}

int main(int argc, char **argv)
{
    bool once = false;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--once") == 0) {
            once = true;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            printf("Usage: %s [--once]\n", argv[0]);
            printf("Real-time Bubble Level, Compass & Sensor HUD for beryl.\n");
            printf("Keys: q=quit  z=zero level  r=reset peak/zero  space=pause\n");
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    struct sensor_paths sp;
    discover_sensors(&sp);

    if (!once) {
        signal(SIGINT, handle_sig);
        signal(SIGTERM, handle_sig);
        atexit(restore_term);
        enter_raw_term();
        /* Clear visible screen (without ESC[3J so Buffyboard is untouched) & hide cursor */
        const char *init_seq = "\033[?25l\033[H\033[2J";
        ssize_t unused = write(STDOUT_FILENO, init_seq, strlen(init_seq));
        (void)unused;
    }

    bool paused = false;
    bool have_smooth = false;
    double sm_pitch = 0.0, sm_roll = 0.0;
    double sm_sin = 0.0, sm_cos = 1.0;
    double zero_pitch = 0.0, zero_roll = 0.0;
    double gyro_peak = 0.0;

    struct sensor_data sd;
    memset(&sd, 0, sizeof(sd));

    char out[16384];

    while (keep_running) {
        if (!paused) {
            read_sensors(&sp, &sd);

            double raw_pitch = 0.0, raw_roll = 0.0;
            if (sd.has_accel) {
                raw_pitch = atan2(sd.ay, hypot(sd.ax, sd.az)) * (180.0 / M_PI);
                raw_roll  = atan2(sd.ax, hypot(sd.ay, sd.az)) * (180.0 / M_PI);
            }
            if (!have_smooth) {
                sm_pitch = raw_pitch;
                sm_roll  = raw_roll;
                if (sd.has_rot) {
                    sm_sin = sin(sd.heading_deg * M_PI / 180.0);
                    sm_cos = cos(sd.heading_deg * M_PI / 180.0);
                }
                have_smooth = true;
            } else {
                const double alpha = 0.35;
                sm_pitch = sm_pitch + alpha * (raw_pitch - sm_pitch);
                sm_roll  = sm_roll  + alpha * (raw_roll  - sm_roll);
                if (sd.has_rot) {
                    double r = sd.heading_deg * M_PI / 180.0;
                    sm_sin = sm_sin + 0.30 * (sin(r) - sm_sin);
                    sm_cos = sm_cos + 0.30 * (cos(r) - sm_cos);
                }
            }

            if (sd.has_gyro) {
                double gmag = sqrt(sd.gx * sd.gx + sd.gy * sd.gy + sd.gz * sd.gz);
                if (gmag > gyro_peak)
                    gyro_peak = gmag;
            }
        }

        double disp_pitch = sm_pitch - zero_pitch;
        double disp_roll  = sm_roll  - zero_roll;
        double disp_head  = atan2(sm_sin, sm_cos) * (180.0 / M_PI);
        if (disp_head < 0.0)
            disp_head += 360.0;

        struct cell lvl[LEVEL_H][LEVEL_W];
        struct cell cmp[COMPASS_H][COMPASS_W];
        draw_level_canvas(lvl, disp_pitch, disp_roll, sd.has_accel);
        draw_compass_canvas(cmp, disp_head, sd.has_rot);

        size_t pos = 0;
        if (!once)
            pos += snprintf(out + pos, sizeof(out) - pos, "\033[H");

        pos += snprintf(out + pos, sizeof(out) - pos,
            CYN "============================================================================" RST "\033[K\n"
            WHT "  BERYL SENSOR HUD" RST "   " DIM "[q:quit | z:zero | r:reset | space:pause]" RST "   %s\033[K\n"
            CYN "============================================================================" RST "\033[K\n\033[K\n",
            paused ? YLW "PAUSED" RST : GRN "LIVE 20Hz" RST);

        pos += snprintf(out + pos, sizeof(out) - pos,
            "       " WHT "BUBBLE LEVEL (Pitch / Roll)" RST "              " WHT "COMPASS (Magnetic)" RST "\033[K\n");

        for (int y = 0; y < LEVEL_H; y++) {
            pos += snprintf(out + pos, sizeof(out) - pos, "        ");
            pos = append_row(out, pos, sizeof(out), lvl[y], LEVEL_W);
            pos += snprintf(out + pos, sizeof(out) - pos, "            ");
            pos = append_row(out, pos, sizeof(out), cmp[y], COMPASS_W);
            pos += snprintf(out + pos, sizeof(out) - pos, "\033[K\n");
        }

        double tilt = hypot(disp_pitch, disp_roll);
        const char *tcol = (tilt <= 1.5) ? GRN : ((tilt <= 12.0) ? YLW : RED);
        const char *orient = sd.has_accel ? orientation_label(sd.ax, sd.ay, sd.az) : "NO ACCEL";
        const char *tare_tag = (fabs(zero_pitch) > 0.01 || fabs(zero_roll) > 0.01) ? " (zeroed)" : "";

        pos += snprintf(out + pos, sizeof(out) - pos,
            "      Pitch: %s%+6.1f deg" RST "  Roll: %s%+6.1f deg" RST "        Heading: " WHT "%5.1f deg  " RED "%s" RST "\033[K\n",
            tcol, disp_pitch, tcol, disp_roll, disp_head, sd.has_rot ? cardinal_16(disp_head) : "---");
        pos += snprintf(out + pos, sizeof(out) - pos,
            "      State: " CYN "%-22s" RST "%-9s  Tilt   : %s%5.1f deg" RST "\033[K\n\033[K\n",
            orient, tare_tag, tcol, tilt);

        pos += snprintf(out + pos, sizeof(out) - pos,
            DIM "----------------------------------------------------------------------------" RST "\033[K\n");

        if (sd.has_accel) {
            double amag = sqrt(sd.ax * sd.ax + sd.ay * sd.ay + sd.az * sd.az);
            pos += snprintf(out + pos, sizeof(out) - pos,
                "  " RED "ACCEL" RST " (lsm6dsvq)  X:%+6.2f  Y:%+6.2f  Z:%+6.2f m/s2   |a|:%5.2f m/s2\033[K\n",
                sd.ax, sd.ay, sd.az, amag);
        } else {
            pos += snprintf(out + pos, sizeof(out) - pos,
                "  " RED "ACCEL" RST " (lsm6dsvq)  " YLW "unavailable" RST "\033[K\n");
        }

        if (sd.has_gyro) {
            pos += snprintf(out + pos, sizeof(out) - pos,
                "  " RED "GYRO " RST " (lsm6dsvq)  X:%+6.1f  Y:%+6.1f  Z:%+6.1f deg/s  Peak:%5.1f deg/s\033[K\n",
                sd.gx, sd.gy, sd.gz, gyro_peak);
        } else {
            pos += snprintf(out + pos, sizeof(out) - pos,
                "  " RED "GYRO " RST " (lsm6dsvq)  " YLW "unavailable" RST "\033[K\n");
        }

        if (sd.has_mag) {
            double bmag = sqrt(sd.mx * sd.mx + sd.my * sd.my + sd.mz * sd.mz);
            pos += snprintf(out + pos, sizeof(out) - pos,
                "  " RED "MAG  " RST " (qmc6308)   X:%+6.1f  Y:%+6.1f  Z:%+6.1f        |B|:%6.1f\033[K\n",
                sd.mx, sd.my, sd.mz, bmag);
        } else {
            pos += snprintf(out + pos, sizeof(out) - pos,
                "  " RED "MAG  " RST " (qmc6308)   " YLW "unavailable" RST "\033[K\n");
        }

        if (sd.has_als) {
            /* Logarithmic light meter 0..30 chars covering ~1..100000 */
            double lv = (sd.als > 1.0) ? log10(sd.als) / 5.5 : 0.0;
            if (lv < 0.0) lv = 0.0;
            if (lv > 1.0) lv = 1.0;
            int filled = (int)llround(lv * 30.0);
            char bar[32];
            for (int k = 0; k < 30; k++)
                bar[k] = (k < filled) ? '#' : '.';
            bar[30] = '\0';
            pos += snprintf(out + pos, sizeof(out) - pos,
                "  " RED "LIGHT" RST " (sip1328)   Raw: %-8.0f [" YLW "%s" RST "]\033[K\n",
                sd.als, bar);
        } else {
            pos += snprintf(out + pos, sizeof(out) - pos,
                "  " RED "LIGHT" RST " (sip1328)   " YLW "unavailable" RST "\033[K\n");
        }

        pos += snprintf(out + pos, sizeof(out) - pos,
            CYN "============================================================================" RST "\033[K\n");

        ssize_t unused = write(STDOUT_FILENO, out, pos);
        (void)unused;

        if (once)
            break;

        struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
        int r = poll(&pfd, 1, FPS_MS);
        if (r > 0 && (pfd.revents & POLLIN)) {
            char ch = 0;
            if (read(STDIN_FILENO, &ch, 1) == 1) {
                if (ch == 'q' || ch == 'Q' || ch == 27 || ch == 3) {
                    break;
                } else if (ch == ' ' || ch == 'p' || ch == 'P') {
                    paused = !paused;
                } else if (ch == 'z' || ch == 'Z') {
                    zero_pitch = sm_pitch;
                    zero_roll  = sm_roll;
                } else if (ch == 'r' || ch == 'R') {
                    zero_pitch = 0.0;
                    zero_roll  = 0.0;
                    gyro_peak  = 0.0;
                }
            }
        }
    }

    return 0;
}
