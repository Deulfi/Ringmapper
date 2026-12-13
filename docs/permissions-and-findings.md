# Permissions and tested findings

What was actually tested, on which phone, and what it showed. Anything not
tested is marked as such.

Test phones:

| Phone | Android | How Ring Mapper runs |
|---|---|---|
| Huawei/Honor BKL-L09 | 10 (EMUI) | Shizuku (adb shell user) |
| Xiaomi Mi 11 Lite 5G (renoir) | 16 (LineageOS 23.2, APatch) | root (`su`) |

Tests ran on 2026-11-26.

## What needs more than a normal app

The daemon needs two things that a normal app can't do:

1. **Open the ring's input device** (`/dev/input/eventN`). This is needed to
   read the ring's touches and to grab it.
2. **Open `/dev/uinput`** to create the virtual devices: the scroll wheel,
   the keys, and the touchscreen used by Alt swipe and Ring swipe.

The exclusive grab (`EVIOCGRAB`) is **not** a separate permission. It's an
`ioctl` on a device you have already opened. Whoever can open the device can
grab it.

### Test: the same probe in three contexts

A small native probe tries to open every `/dev/input/eventN`, grab it (and
release it right away), and create a device through `/dev/uinput`. It ran:

- as the adb shell user: `adb shell`, which is what Shizuku provides;
- as root: `su`, Mi only;
- as an ordinary app: a throwaway test APK that runs the probe from its own
  native library directory, as SELinux domain `untrusted_app`.

| Context | `/dev/input/eventN` open | grab | `/dev/uinput` create | Huawei | Mi |
|---|---|---|---|---|---|
| Ordinary app (`untrusted_app`) | Permission denied (every eventN, and listing the directory) | impossible (not opened) | Permission denied | ✔ | ✔ |
| adb shell (`shell`, Shizuku) | ok | ok | ok | ✔ | ✔ |
| root (`su`) | ok | ok | ok | not tested | ✔ |

Why the shell user can do this: the device nodes are
`root:input 0660 input_device` (`/dev/input/*`) and
`uhid:uhid 0660 uhid_device` (`/dev/uinput`), and the shell user is in both
groups: `input` (1004) and `uhid` (3011). Same on both phones. An app has
neither group.

### Test: Android's `input` command from an app

"Touch swipe" and custom keycodes (`key:N`) use Android's `input` command
instead of `/dev/uinput`. Run from the test app, it fails on both phones with
a `SecurityException`: injecting events needs the `INJECT_EVENTS`
permission. From `adb shell` it works. So those actions also need the shell
user or root.

### Grab is exclusive (Mi)

With the root daemon running, the probe as shell and as root got
`Device or resource busy` when grabbing the ring (`JX-11`). The other devices
grabbed fine. Only one process can hold the grab.

## Why the grab is needed

Android itself opens the ring as a touchscreen: on the Mi, `dumpsys input`
lists it under EventHub as `Classes: TOUCH | TOUCH_MT | EXTERNAL`. Without
the grab, Android would act on the ring's own touches as well as Ring Mapper.
That's the native behavior you see without Ring Mapper, when the ring
performs its own swipes on the screen.

Shown with a fake ring (below): touches that arrive before the daemon's grab
do reach other readers of the device, which includes Android.

**Not tested here:** that apps scroll or react to the real ring's touches
when nothing grabs it. With the fake ring and no daemon, two full swipes in
Settings didn't trigger a back gesture (screen awake). Whether they scrolled
anything wasn't checked.

## Reconnect: the first swipe after the ring wakes (Mi)

The ring sleeps and reconnects over Bluetooth, so its input device appears
again. A fake ring was used here: a uinput device with the JX-11's axes,
replaying the recorded gesture with no X. It drove the real daemon (Alt
swipe only), with the screen on and unlocked, in Settings, with gesture
navigation.

- Old daemon (waits a fixed 300 ms after a new device appears, then grabs).
  The events another reader saw from a swipe starting N ms after the ring
  appeared: 200 ms → 11 of 11, 250 ms → 9, 300 ms → 4, 350 ms and later → 0.
  Once (first swipe 300 ms after connect), Settings closed through the back
  gesture.
- Fixed daemon (commit 6b5f73d, polls every 5 ms until it can open the
  ring): 0 events leaked at 30, 100, 200 and 300 ms, as shell and as root, 3
  runs each. No back gesture. Alt swipes still worked right after a
  reconnect, in portrait and both landscape rotations.
- Control: the same listener with the old daemon saw 2–4 events at 30 ms and
  11 at 100 ms, so the 0s above are real. At 5 ms the listener attaches too
  late to see anything, so that case is unmeasured.

Why a leaked touch is a back gesture: the ring sends no X, and its
`ABS_MT_POSITION_X` is 0, so Android puts the touch on the left edge.

## The ring's own gesture (Mi)

Recorded with `getevent` with the daemon stopped (15 swipes). The ring sends
the same pattern every time, whether swiped fast or slow:

- Ring up: Y goes 350 → 530 in steps of 30 every ~10 ms, then jumps to
  1200 (outside its own 0–1000 range) and lifts. About 45 ms in total.
- Ring down: Y goes 620 → 470, then jumps to 0.
- It never sends X. Its `ABS_X` reads 500 (the middle), but its
  `ABS_MT_POSITION_X`, the one Android's multitouch handling uses, reads 0.
  Seen with `getevent -p` and in `dumpsys input` (`AbsState`).

## Things found by testing the virtual touchscreen

These are Alt swipe and Ring swipe, tested on both phones.

- **Repeated values are dropped.** The kernel drops an `ABS_*` value equal to
  the device's current one. Since Android clears a touch slot when the finger
  lifts, a coordinate missing from a new touch's first frame reads as 0, the
  screen edge. Seen as: sideways swipes going vertical, the status bar
  opening, and (with gesture navigation, Mi) a back gesture when Alt swipe
  and Ring swipe were mixed. Fixed by never repeating the last value sent on
  that device (±1 px). Checked with `getevent`: every touch's first frame has
  both X and Y, for mixed sequences in portrait and both landscape
  rotations. On the Mi the old code left Settings through the back gesture,
  and the fixed code stays. This was one cause of back gestures. The other
  was the reconnect leak above, which happens with Alt swipe alone.
- **Rotation.** Android rotates the virtual touchscreen like a built-in one,
  so coordinates are converted from screen to panel orientation. Checked
  with the pointer-location overlay in 0°, 90° and 270° on both phones.
- **Fling estimate.** Android's fling speed is fitted over the last touch
  points. Replaying the ring's "creep, then one big jump" at a sensible
  length was erratic: on the Huawei, a native list gave 867..1277 px for the
  same setting, sometimes in the wrong direction. A pause of more than 40 ms
  before lifting counts as a stopped finger, so there is no fling. Ring
  swipe therefore uses a smooth accelerating (t²) flick with a touch point
  every 8 ms and an immediate lift. It's consistent within a few percent per
  setting from speed 100 on, about ±12% at speed 50. Sending points every 4
  or 2 ms was not steadier.
- **Fast repeated swipes.** In Chrome, flings stack when the next swipe comes
  within about 100 ms (×1/50: 4 swipes ≈ 12,600 px instead of ≈ 3,500). In a
  native list there was only slight stacking. That's app behavior and
  happens with a finger too.
- **Speed of `input touchscreen swipe`** (Touch swipe): on the Huawei it took
  1.1 s for a 200 ms swipe, about 0.9 s of which is starting the command.
  Alt swipe and Ring swipe avoid that.

## Glide swipe, first version (2026-12-08)

Glide swipe is no longer a separate action: since 2026-12-13 it is how Touch
swipe works for up and down.

Replaced the same day, see the next section. The title-bar, sideways and Android 7
findings still hold.

Tested with a fake ring (uinput device replaying the recorded flicks) and a
test app that logs touches, scroll position and clicks, with a native
`ListView` and a `WebView`. Phones: Huawei BKL-L09 (Android 10, shell user) and
Cubot MAX (Android 7.1.2, root; older than the app supports, daemon only). Not
tested with the real ring. `daemon/test_glide.py` checks the same code on a PC.

- The ring only sends finished ~45 ms flicks, so "still swiping" can't be read
  from it. A flick counts as the same swipe if it comes within 350 ms.
- Flicks 130-300 ms apart join. 12 flicks at 130 ms scroll about 2,100-2,300 px
  on the Huawei (2,160 ideal) and 1,210-1,240 px on the Cubot (1,272 ideal).
  Nothing moves after the final lift (1-2 px), so there is no fling.
- Out of screen: the finger lifts and goes down again 8 ms later. In a WebView
  trace on the Cubot the page stood still for one frame (33 ms between updates).
- **Where the finger goes down matters.** At 20% of the height it hit the app's
  title bar in landscape and nothing scrolled. Now 40% there, 25% in portrait.
- **Very fast steps overshoot.** At a duration of 30 ms the native list on the
  Huawei jumped back about 220 px over 6 flicks. 100 ms didn't, so that's the minimum.
- **Sideways on a vertical list is a long-press.** List rows don't cancel a
  press when the finger moves sideways inside them, and Glide holds long enough.
- A touch sent with `input touchscreen` during a glide takes over: Android
  cancels the glide. The next time the glide finger goes down (a flick, or
  running out of screen) it cancels that touch in turn. On the Cubot both were
  cancelled.
- If the ring disconnects mid-glide, the finger lifts while moving, so there is
  a normal fling.
- Landscape doesn't work on Android 7: `dumpsys window displays` doesn't print
  the rotation there.

## Glide swipe, steady speed (2026-12-08)

The first version still felt like starting and stopping on the Mi with the real
ring (multiplier -4, speed 250). It braked after every flick, and at that
length it lifted and started again on nearly every one. Now the speed stays
level for the speed setting + 200 ms after each flick, then brakes over 300 ms. When
the finger runs out of screen, a second one goes down before the first lifts.

Page speed on the Cubot (fake ring, 14 flicks with +-40 ms jitter, multiplier
-4, speed 250, `ListView` and WebView 91), measured over 80 ms windows:

| | First version | Steady speed |
|---|---|---|
| Flicks 300 ms apart | 125-8,325 px/s | 1,062-1,675 px/s |
| Flicks 400 ms apart | 50-5,975 px/s | 788-1,225 px/s |
| Touches per run | 9-12 | 1 |

Scrolled distance was 5,820-5,950 px (5,964 ideal). The first version overshot
in the list (up to 11,679 px), because lifting while moving added flings. The
two-finger hand-over caused no clicks. Not tested: newer WebViews, and apps
with their own two-finger gestures.

## Stop or Apply right after the ring disconnected (2026-12-08)

A signal that arrived while the daemon was looking through the input devices,
just before it blocked, was lost until the next device change: it only quit or
reloaded when the ring came back. Seen on the Cubot. Fixed by only letting
signals in while waiting (`ppoll`). Stopping 0-800 ms after a disconnect now
ends it within about 0.4 s, on both phones.
