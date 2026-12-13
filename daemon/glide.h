/* "swipe" (Touch swipe) up or down: one movement that keeps going while ring swipes keep coming.

   The ring only reports finished ~45 ms flicks, so there is no "still holding"
   to follow. Instead every flick adds distance to a finger that stays down.
   After a flick the finger moves at a steady speed for the cruise time, then
   brakes to a stop over GLIDE_BRAKE_US and lifts, so there is no fling. The
   speed is whatever uses up the distance left by then. A flick that comes
   within the cruise time finds the finger at full speed: regular flicks give
   one even movement (its speed settles at distance per flick / time between
   flicks), not a start and stop each time.

   When it runs out of screen, a second finger goes down at the starting point
   and only then the first one lifts. Apps carry on with the finger that is
   left, so the page isn't let go.

   Only the gesture logic, no I/O, so test_glide.py can run it on a PC. Positions
   are display pixels along the axis of movement; times are microseconds. */

#define GLIDE_FRAME_US 8000
#define GLIDE_BRAKE_US 300000
#define GLIDE_RAMP_US  25000                     /* smooths the speed change a flick causes */
#define GLIDE_STOP_US  60000                     /* stand still this long before lifting (Android: > 40 ms = stopped) */

enum { GLIDE_DOWN, GLIDE_MOVE, GLIDE_UP };

/* provided by the includer; slot = finger 0 or 1, axis 0 = x, 1 = y */
static void glide_touch(int what, int slot, int rot, int axis, int pos);

static struct {
    int active, slot;
    int rot, axis, lo, hi, min_grip, sent;       /* lo..hi = where the finger may go */
    int from_lo, from_hi;                        /* where it goes down */
    double pos, left, v;                         /* left = signed distance still to go, v = px per us */
    long cruise_us, flick_at, last_step, last_move, keep_until;
} glide;

/* The ring is being touched: don't lift before this flick is in. */
static void glide_keep(long now) { glide.keep_until = now + 150000; }

static void glide_grip(long now) {
    glide.pos = glide.left < 0 ? glide.from_hi : glide.from_lo;
    glide.sent = (int)glide.pos;
    glide.last_move = now;
    glide_touch(GLIDE_DOWN, glide.slot, glide.rot, glide.axis, glide.sent);
}

static void glide_end(long now) {
    if (!glide.active) return;
    /* Older Android reports the last speed even after a pause, unless
       another move follows the pause. So send one before lifting. */
    if (now - glide.last_move > 40000) glide_touch(GLIDE_MOVE, glide.slot, glide.rot, glide.axis, glide.sent);
    glide_touch(GLIDE_UP, glide.slot, glide.rot, glide.axis, glide.sent);
    glide.active = 0;
}

/* One ring flick. size = display size along the axis, long_side = longest
   screen side. rot is only used if this starts a new movement. */
static void glide_add(long now, int rot, int axis, int size, int long_side, int dist, int duration_ms) {
    if (!dist) return;
    if (glide.active && glide.axis != axis) glide_end(now);
    /* 200 ms on top, so flicks at a comfortable pace still arrive in time */
    glide.cruise_us = (duration_ms < 0 ? 200 : duration_ms + 200) * 1000L;
    glide.flick_at = now;
    if (!glide.active) {
        glide.active = 1;
        glide.slot = 0;
        glide.rot = rot; glide.axis = axis;
        /* Only where the finger goes down decides what it scrolls: below the
           app's title bar (22% of the height in landscape) and above an open
           keyboard. After that it may move over both. */
        glide.lo = size / 12;
        glide.hi = size - size / 12;
        glide.from_lo = !axis ? size / 5 : size < long_side ? size * 2 / 5 : size / 4;
        glide.from_hi = !axis ? size * 4 / 5 : size * 3 / 5;
        /* never put a finger down for less than this: a touch that hardly
           moves is a tap (Android: under 8 dp, about 1% of the long side) */
        glide.min_grip = long_side / 24;
        glide.left = dist;
        glide.v = 0;
        glide.last_step = now;
        glide_grip(now);
    } else if ((glide.left > 0) != (dist > 0) && glide.left != 0) {
        glide.left = dist;                       /* turned around: forget what was left */
        glide.v = 0;
    } else {
        glide.left += dist;
    }
}

/* Call about every GLIDE_FRAME_US while glide.active. */
static void glide_step(long now) {
    long dt = now - glide.last_step;
    if (!glide.active || dt < GLIDE_FRAME_US) return;
    if (dt > 50000) dt = 50000;                  /* we were stalled: don't jump */
    glide.last_step = now;

    if (glide.left == 0) {
        if (now >= glide.keep_until && now - glide.last_move >= GLIDE_STOP_US) glide_end(now);
        return;
    }

    long cruise = glide.flick_at + glide.cruise_us - now;
    if (cruise > 0) {
        double v = glide.left / (cruise + GLIDE_BRAKE_US / 2);
        glide.v += (v - glide.v) * dt / (GLIDE_RAMP_US + dt);
    } else if (cruise + GLIDE_BRAKE_US > dt) {
        glide.v = 2 * glide.left / (cruise + GLIDE_BRAKE_US);   /* straight down to 0 */
    } else {
        glide.v = glide.left / dt;               /* last bit */
    }
    double d = glide.v * dt;
    if (d / glide.left > 1) d = glide.left;

    double left = glide.left < 0 ? -glide.left : glide.left;
    if (left >= glide.min_grip && (d < 0 ? glide.pos + d < glide.lo : glide.pos + d > glide.hi)) {
        int old = glide.slot, old_pos = glide.sent;   /* a shorter rest just runs on */
        glide.slot = !old;
        glide_grip(now);
        glide_touch(GLIDE_UP, old, glide.rot, glide.axis, old_pos);
    }
    glide.pos += d;
    glide.left -= d;
    if ((int)glide.pos != glide.sent) {
        glide.sent = (int)glide.pos;
        glide.last_move = now;
        glide_touch(GLIDE_MOVE, glide.slot, glide.rot, glide.axis, glide.sent);
    }
}
