# Ring Mapper

Makes cheap Bluetooth ring clickers (JX-11 and look-alikes) usable on Android.
Choose what each swipe on the ring does: scroll, turn pages, skip chapters,
control media, or press any key.

Works without root through [Shizuku](https://shizuku.rikka.app/), or with root.

<img width="240" height="240" alt="JX-11 ring" src="https://github.com/user-attachments/assets/48cfa59f-4ef1-4b41-a216-cbb417a7c481" />

Out of the box, one swipe on these rings can throw you to the end of the page.
They act as a touchscreen and don't send key presses, so apps like Key Mapper
can't remap them. Ring Mapper reads the ring directly and runs the action you
picked instead.

## Features

- A separate action for swipe up, down, left and right
- Adjustable scroll amount, swipe distance and swipe speed
- Profiles, for example one for reading and one for music
- Keeps working with the app closed, and when the ring reconnects

## Requirements

- Android 8.0 or newer, 64-bit ARM
- Shizuku, or root (Magisk, APatch or KernelSU)

## Setup

1. Pair the ring over Bluetooth.
2. Install the APK from [Releases](../../releases).
3. Without root: install and start Shizuku, then tap **Grant Shizuku permission** in Ring Mapper.
4. Under **Ring device name**, tap **Pick…** and choose your ring.
5. Choose an action for each direction and tap **Apply & start**.

After a reboot, Ring Mapper has to be started again. With root, tick **Start at
boot**. With Shizuku, start Shizuku first, then tap **Apply & start**. **Start
at boot** also works if your Shizuku starts at boot.

## Actions

| Action | Good for |
|---|---|
| Scroll up / down | Web pages, feeds |
| Touch, Ring or Alt swipe | Apps that need a finger swipe, see below |
| D-pad, Page up / down | Page or chapter turns in many readers |
| Volume up / down | Readers that turn pages with the volume keys |
| Media previous / next / play-pause | Music, podcasts, audiobooks |
| Space, Enter, Back, Custom keycode | Anything else. Custom takes any [Android keycode](https://developer.android.com/reference/android/view/KeyEvent#constants_1) |

The **multiplier** repeats an action, so 3 means three scroll steps per swipe.

### Swipe types

These imitate a finger on the screen. Here the multiplier sets the distance, and
a negative value reverses the direction. **Swipe speed** is the duration in
milliseconds: lower is faster.

- **Touch swipe**: start with this one. Up and down, the page keeps moving while
  you keep swiping, then stops softly. If it slows down between swipes, raise the
  swipe speed value. Left and right are plain, single swipes.
- **Ring swipe**: a short flick.
- **Alt swipe**: slower to react. Use it only if the others don't work on your phone.

## Troubleshooting

| Problem | Fix |
|---|---|
| Ring is not in the list | Check that it's connected over Bluetooth, then reopen the picker. |
| Scrolling stops after switching screens | Tap once inside the app you want to scroll. |
| A mouse cursor shows up | Android needs one for scrolling. Use a swipe or key action instead. |
| "Another ring_mapper is already running" | Stop the other one, usually the root module. |
| Nothing happens with Shizuku | Some phones may block Shizuku from reading input devices. Try root if you have it, and please [open an issue](../../issues). |

## Root module

There is also a Magisk / APatch / KernelSU module with a WebUI, if you prefer
that over the app. It starts at boot. Install the ZIP from
[Releases](../../releases) in your root manager. Magisk needs an extra app to open
the WebUI, such as [KsuWebUIStandalone](https://github.com/5ec1cff/KsuWebUIStandalone).
Use either the module or the app, not both.

## Building

```
cd android && ./gradlew assembleRelease   # JDK 17 and the Android SDK
```

The background program is included prebuilt. If you change the C code, rebuild
it first with `NDK=/path/to/ndk daemon/build.sh`.

Technical notes are in [docs/permissions-and-findings.md](docs/permissions-and-findings.md).

## License

[MIT](LICENSE)
