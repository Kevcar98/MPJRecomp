/* M11: a virtual Joy-Con's motion sensor (NOTES "fake motion"). The motion-control minigames read the Joy-Con's six-axis
 * sensor; a pad without a gyro, or the keyboard, would only ever report "lying still". Here the player's tilt input turns
 * a virtual Joy-Con (eased, up to 45 degrees), and the swing button gives it one quick swing (held: one after another);
 * the sensor readings follow from its orientation, frame to frame.
 *
 * Axes: the Joy-Con's x and y as its stick's (the same quarter turn hid.c gives a sideways Joy-Con's stick), z out of its
 * face. At rest, face up, acceleration (0, 0, -1) (hid.c's rest state). NONE of the signs is verified on a console: they
 * were chosen so that the minigames tested react the right way round (NOTES), and MPJ_MOTION_FLIP=r / p / rp turns the
 * roll / pitch the other way for tests. */
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "motion.h"

const char *mpj_ini(const char *key, const char *fallback);      /* system layer */
void mpj_log_to(const char *file, const char *fmt, ...);
double mpj_uptime(void);

#define PI 3.14159265358979
#define TILT_MAX (45.0 * PI / 180.0)
#define TILT_EASE 0.06                       /* s: how quickly the Joy-Con follows the stick */
#define SWING_UP 0.10                        /* s: the swing's way out */
#define SWING_BACK 0.20                      /* s: and back */
#define SWING_ANGLE (80.0 * PI / 180.0)
#define SWING_PUSH 3.0                       /* G along the Joy-Con's forward axis at the swing's fastest */

static volatile LONG g_mode = -1;
static int parse_mode(const char *v) { return v && !_stricmp(v, "fake") ? MOTION_FAKE : v && !_stricmp(v, "real") ? MOTION_REAL : MOTION_AUTO; }
int motion_mode(void) {
    if (g_mode < 0) { const char *e = getenv("MPJ_MOTION"); InterlockedExchange(&g_mode, parse_mode(e ? e : mpj_ini("motion", "auto"))); }
    return (int)g_mode;
}
/* the PC menu's Motion controls row (graphics/wt/pcmenu.c, through graphics/compat/stubs.c): at once */
int mpjinput_motion_set(const char *val) { InterlockedExchange(&g_mode, parse_mode(val)); return 1; }

/* mpj.ini motion_sensitivity (the emulated tilt's reach; a real sensor's turning speed) and motion_swing_strength (the
 * emulated swing's size and push), percent, 100 = as before; the PC menu's rows set them at once */
static volatile LONG g_sens = -1, g_swing = -1;
static LONG pct(const char *v) { int p = v ? atoi(v) : 100; return p < 10 ? 10 : p > 300 ? 300 : p; }
double motion_sensitivity(void) { if (g_sens < 0) InterlockedExchange(&g_sens, pct(mpj_ini("motion_sensitivity", "100"))); return g_sens / 100.0; }
static double swing_strength(void) { if (g_swing < 0) InterlockedExchange(&g_swing, pct(mpj_ini("motion_swing_strength", "100"))); return g_swing / 100.0; }
int mpjinput_motion_scale_set(const char *key, const char *val) {
    if (!strcmp(key, "motion_sensitivity")) InterlockedExchange(&g_sens, pct(val));
    else if (!strcmp(key, "motion_swing_strength")) InterlockedExchange(&g_swing, pct(val));
    else return hid_motion_key_set(key, val);           /* [mpj] 2026-12-04: motion_tilt (hid.c) */
    return 1;
}

typedef struct {
    int on;
    double last, roll, pitch, swing_t;       /* swing_t: time into the current swing, < 0 none */
    int swings, axis, sign;                  /* the swing's axis (0 right, 1 forward, 2 up) and direction */
    double r[9];                             /* the orientation of the last read (rows: the Joy-Con's axes in the world) */
    float accel[3], gyro[3], angle[3];
} Vj;
static Vj g_vj[8];
static SRWLOCK g_lock = SRWLOCK_INIT;

static double now_s(void) {
    static LARGE_INTEGER f; LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
/* rotation by angle a about the unit axis u, as a matrix acting on column vectors */
static void axis_rot(const double u[3], double a, double m[9]) {
    double c = cos(a), s = sin(a), t = 1 - c, x = u[0], y = u[1], z = u[2];
    m[0] = t * x * x + c;     m[1] = t * x * y - s * z; m[2] = t * x * z + s * y;
    m[3] = t * x * y + s * z; m[4] = t * y * y + c;     m[5] = t * y * z - s * x;
    m[6] = t * x * z - s * y; m[7] = t * y * z + s * x; m[8] = t * z * z + c;
}
static void mul(const double a[9], const double b[9], double o[9]) {
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) o[3 * i + j] = a[3 * i] * b[j] + a[3 * i + 1] * b[3 + j] + a[3 * i + 2] * b[6 + j];
}
static double swing_angle(double t) {        /* the swing's extra pitch t seconds in: out quickly, back slower */
    if (t < 0) return 0;
    double a = SWING_ANGLE * swing_strength();
    if (a > 170.0 * PI / 180.0) a = 170.0 * PI / 180.0;
    if (t < SWING_UP) return a * sin(PI / 2 * t / SWING_UP);
    if (t < SWING_UP + SWING_BACK) return a * cos(PI / 2 * (t - SWING_UP) / SWING_BACK);
    return 0;
}

void motion_fake(int p, float tx, float ty, int swing, uint32_t hold, float accel[3], float gyro[3], float angle[3], float dir[9]) {
    if (p < 0 || p > 7) p = 0;
    AcquireSRWLockExclusive(&g_lock);
    Vj *v = &g_vj[p];
    double t = now_s();
    if (!v->on) { memset(v, 0, sizeof *v); v->on = 1; v->last = t; v->swing_t = -1; v->r[0] = v->r[4] = v->r[8] = 1; v->accel[2] = getenv("MPJ_MOTION_GRAV") && atof(getenv("MPJ_MOTION_GRAV")) > 0 ? 1.0f : -1.0f; }
    double dt = t - v->last;
    if (dt >= 0.0005) {                        /* several reads in one frame (two handles, a history): the same state */
        if (dt > 0.1) dt = 0.1;
        v->last = t;
        static int flip = -1;
        if (flip < 0) { const char *e = getenv("MPJ_MOTION_FLIP"); flip = (e && strchr(e, 'r') ? 1 : 0) | (e && strchr(e, 'p') ? 2 : 0); }
        /* the tilt, eased toward the stick */
        double k = 1 - exp(-dt / TILT_EASE), tm = TILT_MAX * motion_sensitivity();
        if (tm > 85.0 * PI / 180.0) tm = 85.0 * PI / 180.0;
        v->roll += (tx * tm - v->roll) * k;
        v->pitch += (ty * tm - v->pitch) * k;
        /* the swing: on a press, and again while held once the last one is over */
        if (v->swing_t >= 0) { v->swing_t += dt; if (v->swing_t >= SWING_UP + SWING_BACK) v->swing_t = -1; }
        if (swing && v->swing_t < 0) {
            v->swing_t = 0; v->axis = 0; v->sign = -1;      /* about the right axis, the far end coming up: the swing minigame tested takes it (MPJ_MOTION_SWINGTEST) */
            if (getenv("MPJ_MOTION_SWINGTEST")) {      /* TEST: three swings about each axis, each way: x+, x-, y+, y-, z+, z- */
                int var = (v->swings / 3) % 6;
                v->axis = var / 2; v->sign = var % 2 ? -1 : 1;
                if (v->swings % 3 == 0) mpj_log_to("hid.log", "swing test at %.2f s: axis %c, sign %+d", mpj_uptime(), "xyz"[v->axis], v->sign);
            }
            v->swings++;
        }
        double sw = swing_angle(v->swing_t);
        /* the player's right and forward (away from them) in the Joy-Con's axes: upright, as the Joy-Con; sideways, a quarter turn */
        double right[3] = {1, 0, 0}, fwd[3] = {0, 1, 0};
        if (hold == 1) { right[0] = 0; right[1] = 1; fwd[0] = -1; fwd[1] = 0; }
        double roll = (flip & 1) ? -v->roll : v->roll, pitch = (flip & 2) ? -v->pitch : v->pitch;
        double up[3] = {0, 0, 1};
        const double *sax = v->axis == 0 ? right : v->axis == 1 ? fwd : up;
        double a[9], b[9], c[9], ab[9], r[9];
        axis_rot(fwd, roll, a);                  /* tilt right: about the forward axis */
        axis_rot(right, -pitch, b);              /* tilt forward: about the right axis, the far end going down */
        axis_rot(sax, -v->sign * sw, c);         /* the swing */
        mul(a, b, ab); mul(ab, c, r);            /* r: the Joy-Con's frame -> the world (columns: its axes in the world) */
        /* angular velocity in the Joy-Con's frame: from the change of orientation, dR = R_old^T R_new ~ I + [w] dt */
        double d[9];
        for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++)
            d[3 * i + j] = v->r[i] * r[j] + v->r[3 + i] * r[3 + j] + v->r[6 + i] * r[6 + j];
        double w[3] = {(d[7] - d[5]) / 2 / dt, (d[2] - d[6]) / 2 / dt, (d[3] - d[1]) / 2 / dt};
        for (int i = 0; i < 3; i++) { v->gyro[i] = (float)(w[i] / (2 * PI)); v->angle[i] += v->gyro[i] * (float)dt; }
        /* acceleration: gravity (0, 0, -1) of the world in the Joy-Con's frame (R^T g), plus the swing's push forward */
        static double gs;
        if (!gs) { const char *e = getenv("MPJ_MOTION_GRAV"); gs = e && atof(e) > 0 ? 1.0 : -1.0; }      /* TEST: gravity's sign */
        for (int i = 0; i < 3; i++) v->accel[i] = (float)(gs * r[6 + i]);
        if (v->swing_t >= 0 && v->swing_t < SWING_UP) {
            double push = SWING_PUSH * swing_strength() * sin(PI * v->swing_t / SWING_UP);
            for (int i = 0; i < 3; i++) v->accel[i] += (float)(push * fwd[i]);
        }
        memcpy(v->r, r, sizeof r);
    }
    memcpy(accel, v->accel, sizeof v->accel); memcpy(gyro, v->gyro, sizeof v->gyro); memcpy(angle, v->angle, sizeof v->angle);
    for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) dir[3 * i + j] = (float)v->r[3 * j + i];      /* row i: the Joy-Con's axis i in the world */
    ReleaseSRWLockExclusive(&g_lock);
}

int motion_fake_moving(int p) {
    if (p < 0 || p > 7) return 0;
    AcquireSRWLockShared(&g_lock);
    const float *g = g_vj[p].gyro;
    int m = g_vj[p].on && g[0] * g[0] + g[1] * g[1] + g[2] * g[2] > 0.0004f;
    ReleaseSRWLockShared(&g_lock);
    return m;
}
