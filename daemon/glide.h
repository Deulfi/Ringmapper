/* "glide_swipe": one finger that stays on the screen while ring swipes keep coming.

   The ring only reports finished ~45 ms flicks, so there is no "still holding"
   to follow. Instead every flick adds distance to the finger that is already
   down, and the finger lifts once no flick came for GLIDE_JOIN_MS. It moves
   fast first and slows down (speed ~ distance left), so more flicks = further
   and faster, and it is standing still when it lifts: no fling on top.

   When it runs out of screen it lifts while moving, goes down again at the
   starting point one frame later, and carries on with what is left.

   Only the gesture logic, no I/O, so test_glide.py can run it on a PC. Positions
   are display pixels along the axis of movement; times are microseconds. */

#define GLIDE_FRAME_US 8000
#define GLIDE_JOIN_MS  350                       /* a flick within this joins the swipe */
#define GLIDE_STOP_US  60000                     /* stand still this long before lifting (Android: > 40 ms = stopped) */

enum { GLIDE_DOWN, GLIDE_MOVE, GLIDE_UP };

/* provided by the includer; axis 0 = x, 1 = y */
static void glide_touch(int what, int rot, int axis, int pos);

static struct {
    int active, down;                            /* active && !down = between two grips */
    int rot, axis, lo, hi, min_grip, sent;       /* lo..hi = where the finger may go */
    int from_lo, from_hi;                        /* where it goes down */
    double pos, left, tau_us;                    /* left = signed distance still to go */
    long last_step, last_move, release_at;
} glide;

static void glide_keep(long now, int ms) {
    if (glide.release_at < now + ms * 1000L) glide.release_at = now + ms * 1000L;
}

static void glide_grip(long now) {
    glide.pos = glide.left < 0 ? glide.from_hi : glide.from_lo;
    glide.sent = (int)glide.pos;
    glide.down = 1;
    glide.last_move = now;
    glide_touch(GLIDE_DOWN, glide.rot, glide.axis, glide.sent);
}

static void glide_end(long now) {
    if (glide.active && glide.down) {
        /* Older Android reports the last speed even after a pause, unless
           another move follows the pause. So send one before lifting. */
        if (now - glide.last_move > 40000) glide_touch(GLIDE_MOVE, glide.rot, glide.axis, glide.sent);
        glide_touch(GLIDE_UP, glide.rot, glide.axis, glide.sent);
    }
    glide.active = glide.down = 0;
}

/* One ring flick. size = display size along the axis, long_side = longest
   screen side. rot is only used if this starts a new swipe. */
static void glide_add(long now, int rot, int axis, int size, int long_side, int dist, int duration_ms) {
    if (!dist) return;
    if (glide.active && glide.axis != axis) glide_end(now);
    if (duration_ms < 100) duration_ms = 100;    /* faster steps made a native list overshoot and jump back */
    glide.tau_us = duration_ms * 1000.0 / 3;     /* 95% of the way after duration_ms */
    if (!glide.active) {
        glide.active = 1;
        glide.rot = rot; glide.axis = axis;
        glide.lo = glide.from_lo = size / 5;
        glide.hi = glide.from_hi = size * 4 / 5;
        if (axis) {
            /* Only where the finger goes down decides what it scrolls: below
               the app's title bar (22% of the height in landscape) and above
               an open keyboard. After that it may move over both. */
            glide.from_lo = size < long_side ? size * 2 / 5 : size / 4;
            glide.from_hi = size * 3 / 5;
        }
        /* never put the finger down for less than this: a touch that hardly
           moves is a tap (Android: under 8 dp, about 1% of the long side) */
        glide.min_grip = long_side / 24;
        glide.left = dist;
        glide.last_step = now;
        glide.release_at = 0;
        glide_grip(now);
    } else if ((glide.left > 0) != (dist > 0)) {
        glide.left = dist;                       /* turned around: forget what was left */
    } else {
        glide.left += dist;
    }
    glide_keep(now, GLIDE_JOIN_MS);
}

/* Call about every GLIDE_FRAME_US while glide.active. */
static void glide_step(long now) {
    long dt = now - glide.last_step;
    if (!glide.active || dt < GLIDE_FRAME_US) return;
    if (dt > 50000) dt = 50000;                  /* we were stalled: don't jump */
    glide.last_step = now;

    if (!glide.down) { glide_grip(now); return; }

    double left = glide.left < 0 ? -glide.left : glide.left;
    int at_end = glide.left < 0 ? glide.pos <= glide.lo : glide.pos >= glide.hi;
    if (at_end && left >= glide.min_grip) {      /* a shorter rest just runs on past the zone */
        glide_touch(GLIDE_UP, glide.rot, glide.axis, glide.sent);
        glide.down = 0;
        return;
    }
    if (left >= 1) {
        double d = glide.left * dt / (glide.tau_us + dt);
        /* a big step ends at the zone's end; the rest is done by the next grip */
        if (left >= glide.min_grip) {
            if (glide.pos + d < glide.lo && d < 0) d = glide.lo - glide.pos;
            if (glide.pos + d > glide.hi && d > 0) d = glide.hi - glide.pos;
        }
        glide.pos += d;
        glide.left -= d;
        if ((int)glide.pos != glide.sent) {
            glide.sent = (int)glide.pos;
            glide.last_move = now;
            glide_touch(GLIDE_MOVE, glide.rot, glide.axis, glide.sent);
        }
    } else if (now >= glide.release_at && now - glide.last_move >= GLIDE_STOP_US) {
        glide_end(now);
    }
}
