"""Runs the daemon's real glide-swipe code on a Windows PC (64-bit Python + the NDK, no phone).

The code is cut out of ring_mapper.c, built as a small DLL, and its events go
through a model of the kernel (repeated ABS values are dropped) and of Android
(a touch slot is cleared on lift, so a missing coordinate reads as 0).
It can't tell how an app feels or reacts; that needs a phone.

Usage: python daemon/test_glide.py      (NDK=... as for build.sh)
"""
import ctypes, glob, os, re, subprocess, tempfile

here = os.path.dirname(os.path.abspath(__file__))
ndk = os.environ.get("NDK") or os.path.join(here, "../android-ndk-r30-windows/android-ndk-r30")
clang = glob.glob(os.path.join(ndk, "toolchains/llvm/prebuilt/*/bin/clang.exe"))[0]
src = open(os.path.join(here, "ring_mapper.c"), encoding="utf-8").read()

def func(name):
    return re.search(r"^(?:static )?void %s\(.*?^}" % name, src, re.S | re.M).group(0)

code = """
#define EV_SYN 0
#define EV_KEY 1
#define EV_ABS 3
#define SYN_REPORT 0
#define ABS_X 0
#define ABS_Y 1
#define ABS_MT_SLOT 0x2f
#define ABS_MT_POSITION_X 0x35
#define ABS_MT_POSITION_Y 0x36
#define ABS_MT_TRACKING_ID 0x39
#define BTN_TOUCH 0x14a
#define BTN_TOOL_FINGER 0x145
int _fltused;
int DllMainCRTStartup(void *a, unsigned b, void *c) { return 1; }
static int strcmp(const char *a, const char *b) { while (*a && *a == *b) a++, b++; return *a - *b; }
typedef void FILE;
#define stderr 0
static void fprintf(FILE *f, const char *s, ...) {}
#define memset(p, v, n) ((p)[0] = (p)[1] = 0)
int SCREEN_W, SCREEN_H; static long T; static void (*CB)(int, int, int);
static int g_touch_last_x[2], g_touch_last_y[2];
static long now_us(void) { return T; }
static void ev_raw(int ui, int t, int c, int v) { CB(t, c, v); }
""" + re.search(r"#define LANDSCAPE_BOOST.*", src).group(0) + "\n" + "\n".join(
    [func("touch_no_repeat_slot"), func("display_to_raw"), '#include "glide.h"', "static int g_glide_ui;",
     func("glide_touch"), func("do_glide_swipe")]) + """
#define API __declspec(dllexport)
API void init(int w, int h, void (*cb)(int, int, int)) { SCREEN_W = w; SCREEN_H = h; CB = cb; memset(g_touch_last_x, 0, 0); memset(g_touch_last_y, 0, 0); }
API void flick(long t, int rot, const char *d, int m, int ms) { T = t; do_glide_swipe(1, rot, d, m, ms); }
API void step(long t) { T = t; glide_step(t); }
API void end(long t) { T = t; glide_end(t); }
API int active(void) { return glide.active; }
"""
tmp = tempfile.mkdtemp()
c, dll = os.path.join(tmp, "glide_test.c"), os.path.join(tmp, "glide_test.dll")
open(c, "w", encoding="utf-8").write(code)
subprocess.check_call([clang, "--target=x86_64-w64-windows-gnu", "-O1", "-Wall", "-ffreestanding", "-fno-builtin",
                       "-nostdlib", "-shared", "-fuse-ld=lld", "-I", here, "-o", dll, c])
lib = ctypes.CDLL(dll)
CB = ctypes.CFUNCTYPE(None, ctypes.c_int, ctypes.c_int, ctypes.c_int)

def run(flicks, w=1080, h=2400, rot=0, ms=200, quit_at=None):
    """flicks: [(ms, direction, mult)]. Returns touches, each a list of (ms, x, y) in display pixels."""
    S = [dict(now={}, slot={}, frame={}, tr=None) for _ in range(2)]   # two fingers
    touches, t, cur = [], 0, 0
    def event(typ, code, val):
        nonlocal cur
        if typ == 3 and code == 0x2f: cur = val
        elif typ == 3 and code >= 0x30:
            f = S[cur]
            if f["now"].get(code, 0 if code != 0x39 else -1) == val: return   # kernel drops it
            f["now"][code] = val; f["frame"][code] = val
        elif typ == 0:
            for f in S:
                frame, slot = f["frame"], f["slot"]
                if not frame: continue
                tid = frame.get(0x39)
                if tid == -1:
                    slot.clear(); f["tr"].append((t / 1000, None, None))
                else:
                    if tid is not None: slot.clear(); f["tr"] = []; touches.append(f["tr"])
                    slot.update(frame)
                    rx, ry = slot.get(0x35, 0), slot.get(0x36, 0)
                    x, y = {0: (rx, ry), 1: (ry, w-1-rx), 2: (w-1-rx, h-1-ry), 3: (h-1-ry, rx)}[rot]
                    f["tr"].append((t / 1000, x, y))
                frame.clear()
    cb = CB(event); lib.init(w, h, cb)
    todo = sorted(flicks)
    while todo or lib.active():
        while todo and todo[0][0] * 1000 <= t:
            _, d, m = todo.pop(0); lib.flick(t, rot, d.encode(), m, ms)
        lib.step(t)
        if quit_at is not None and t >= quit_at * 1000: lib.end(t); break
        t += 1000
        assert t < 60_000_000, "finger never lifted"
    return touches

def speeds(touches, axis, t0, t1, win=48):
    """finger speed (px/s) over windows of win ms, hand-overs included"""
    mv = [(b[0], b[1+axis] - a[1+axis]) for tr in touches for a, b in zip(tr, tr[1:]) if b[1] is not None]
    return [sum(d for t, d in mv if a < t <= a + win) * 1000 / win for a in range(t0, t1 - win, 8)]

def check(name, touches, axis, want, n=None, size=None):
    total = 0
    for tr in touches:
        assert tr[-1][1] is None and all(p[1] is not None for p in tr[:-1]), "down/up not paired"
        pts = [p[1 + axis] for p in tr[:-1]]; cross = [p[2 - axis] for p in tr[:-1]]
        assert max(cross) - min(cross) <= 1, (name, "moves sideways")
        assert min(pts) > size * .03 and max(pts) < size * .97, (name, "too close to an edge", min(pts), max(pts))
        assert max(abs(p - pts[0]) for p in pts) > 40, (name, "touch so short it's a tap")
        total += pts[-1] - pts[0]
    assert abs(total - want) <= 3 * len(touches), (name, total, want)
    if n: assert len(touches) == n, (name, len(touches))
    last = touches[-1]
    assert last[-1][0] - last[-3][0] > 40, (name, "lifts while moving: would fling")
    print(f"ok  {name}: {total} px in {len(touches)} touch(es), {last[-1][0]:.0f} ms")

if __name__ == "__main__":
    H = 2400
    check("1 flick", run([(0, "up", 1)]), 1, -200, 1, H)
    check("3 flicks, 300 ms apart, join", run([(i*300, "up", 1) for i in range(3)]), 1, -600, 1, H)
    check("3 slow flicks stay separate", run([(i*1100, "down", 1) for i in range(3)]), 1, 600, 3, H)
    check("12 fast flicks", run([(i*120, "up", 1) for i in range(12)]), 1, -2400, None, H)
    check("multiplier 10", run([(0, "down", 10)]), 1, 2000, None, H)
    check("negative multiplier", run([(0, "down", -2)]), 1, -400, 1, H)
    check("sideways", run([(i*200, "left", 2) for i in range(5)]), 0, -900, None, 1080)
    for rot in (1, 2, 3):
        size = 1080 if rot & 1 else H
        one = 1080 // 12 * 5 // 4 if rot & 1 else 200
        check(f"rotation {rot*90}", run([(i*150, "up", 1) for i in range(6)], rot=rot), 1, -6*one, None, size)
    for ms in (10, 50, 400, 1000, 2000):
        check(f"speed {ms}", run([(i*250, "up", 1) for i in range(8)], ms=ms), 1, -1600, None, H)
    # turning around keeps the finger down and drops what was left of the old direction
    tr = run([(0, "up", 2), (60, "down", 1)]); ys = [p[2] for p in tr[0][:-1]]
    assert len(tr) == 1 and 195 <= ys[-1] - min(ys) <= 203, (len(tr), ys[-1] - min(ys)); print("ok  turn around")
    tr = run([(0, "up", 1), (150, "left", 2)]); assert len(tr) == 2; print("ok  other axis starts a new touch")
    tr = run([(0, "up", 3)], quit_at=100); assert tr[-1][-1][1] is None; print("ok  quit lifts the finger")
    # the same gesture twice starts on the same pixel: the case that used to read as x=0 / y=0
    for tr in run([(i*1100, "up", 1) for i in range(6)]): assert abs(tr[0][1]-540) <= 1 and abs(tr[0][2]-1440) <= 1, tr[0]
    print("ok  repeated starts keep their coordinates")
    for gap in (150, 300, 400):                  # regular flicks must give an even speed, also across hand-overs
        v = speeds(run([(i*gap, "up", -4) for i in range(14)], ms=250), 1, gap*8, gap*13)
        assert max(v) / min(v) < 1.25, (gap, min(v), max(v))
        print(f"ok  x4 every {gap} ms: speed {min(v):.0f}..{max(v):.0f} px/s")
    check("small screen", run([(i*150, "up", 1) for i in range(9)], w=720, h=1280), 1, -9*106, None, 1280)
