/* M11: a virtual Joy-Con's motion sensor, for the motion-control minigames when the pad has no gyro (input/motion.c).
 * hid.c decides when it is used (motion_mode) and feeds it the player's tilt and swing input. */
#ifndef MPJ_MOTION_H
#define MPJ_MOTION_H
#include <stdint.h>

enum { MOTION_AUTO, MOTION_FAKE, MOTION_REAL };
int motion_mode(void);                           /* mpj.ini motion = auto / fake / real (MPJ_MOTION overrides) */

/* The sensor state of player p's virtual Joy-Con now. tx, ty: the tilt input, -1..1 (right, forward); swing: the swing
 * button held; hold: the game's Joy-Con hold type (0 vertical, 1 horizontal). Out: acceleration (G), angular velocity
 * (revolutions/s), angle (revolutions), direction (3x3, rows = the Joy-Con's x, y, z axes in the world). */
void motion_fake(int p, float tx, float ty, int swing, uint32_t hold, float accel[3], float gyro[3], float angle[3], float dir[9]);
int motion_fake_moving(int p);                   /* turning now (IsSixAxisSensorAtRest) */
int hid_motion_key_set(const char *key, const char *val);      /* [mpj] 2026-12-04: motion_tilt at once (hid.c) */
double motion_sensitivity(void);                 /* mpj.ini motion_sensitivity / 100 (also scales a real sensor's gyro) */
#endif
