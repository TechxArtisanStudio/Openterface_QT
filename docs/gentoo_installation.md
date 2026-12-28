# Gentoo Linux — Building OpenterfaceQT from Source

This guide covers Gentoo-specific build and install steps: the USE flags that
actually matter, the exact CMake invocation, the kernel bits, and the build and
run-time traps that cost real time on a fresh (stable) amd64 system.

Verified on: Gentoo amd64, OpenRC, kernel `6.18.67-gentoo-dist-bin`,
`qtbase-6.11.3-r2`, `qtmultimedia-6.11.3`, CMake 4.3.5, GCC 16.2.1.
The compile takes roughly 10 minutes on 4 cores, plus a minute for
`cmake --install`.

## Table of Contents

- [Option 1: ebuild from this repository (recommended)](#option-1-ebuild-from-this-repository-recommended)
- [Option 2: Manual build](#option-2-manual-build)
- [The one USE flag that decides whether video works](#the-one-use-flag-that-decides-whether-video-works)
- [Switching the media backend](#switching-the-media-backend)
- [Kernel requirements](#kernel-requirements)
- [Device permissions](#device-permissions)
- [Verify the installation](#verify-the-installation)
- [Troubleshooting](#troubleshooting)
- [Uninstallation](#uninstallation)

## Option 1: ebuild from this repository (recommended)

The ebuild lives in this repository under `packaging/gentoo/`; it is a local
ebuild, not part of the Gentoo tree. Register the repository as an overlay and
emerge it:

```bash
# 1. Drop the ebuild into a local overlay
mkdir -p /var/db/repos/local/profiles /var/db/repos/local/metadata
echo local > /var/db/repos/local/profiles/repo_name
printf 'masters = gentoo\n' > /var/db/repos/local/metadata/layout.conf

mkdir -p /var/db/repos/local/app-misc
cp -r /path/to/Openterface_QT/packaging/gentoo/app-misc/openterfaceqt \
      /var/db/repos/local/app-misc/

# 2. Tell portage about the overlay
mkdir -p /etc/portage/repos.conf
printf '[local]\nlocation = /var/db/repos/local\nmasters = gentoo\nauto-sync = no\n' \
    > /etc/portage/repos.conf/local.conf

# 3. Hashes for the release tarball (or use 9999, which pulls from git)
cd /var/db/repos/local/app-misc/openterfaceqt
ebuild openterfaceqt-0.5.34.ebuild manifest

# 4. Accept the keyword — the ebuild is not stabilised
echo 'app-misc/openterfaceqt ~amd64' >> /etc/portage/package.accept_keywords/openterfaceqt

# 5. Build and install
emerge -av app-misc/openterfaceqt
```

`openterfaceqt-9999.ebuild` builds the `main` branch through `git-r3` and needs
no `manifest`. The release ebuild is pinned to the tag `v0.5.34`; upstream
versions the application itself as `0.5.34.336`, the last component being a
build counter, so it is normal for the two to differ.

The ebuild declares `dev-qt/qtmultimedia:6[ffmpeg,v4l]` as a hard dependency,
installs `packaging/openterfaceqt-udev.rules` through `udev_dorules`, and passes
all the CMake options listed below — you do not have to do any of it by hand.

## Option 2: Manual build

### 1. Build dependencies

```bash
# Qt 6 — note qtbase[opengl], which pulls in Qt6OpenGL / Qt6OpenGLWidgets
printf 'dev-qt/qtbase gui widgets opengl dbus network udev\ndev-qt/qtmultimedia ffmpeg v4l\n' \
    >> /etc/portage/package.use/openterfaceqt

# The rest
emerge --ask --oneshot \
    dev-qt/qtbase dev-qt/qtmultimedia dev-qt/qtsvg dev-qt/qtserialport \
    dev-libs/libgudev dev-libs/libserialport dev-libs/libusb \
    media-libs/libv4l media-libs/gstreamer media-libs/gst-plugins-base \
    media-plugins/gst-plugins-v4l2 media-plugins/gst-plugins-jpeg \
    media-video/ffmpeg x11-libs/libXi x11-libs/libXv x11-libs/libxkbcommon \
    dev-build/cmake virtual/pkgconfig
```

Three of these are easy to miss and each one breaks something:

- `dev-qt/qtbase` must be built with `USE=opengl`. The stable binpkg defaults
  to `-opengl`, and `Configuration.cmake` requires `Qt6::OpenGL` and
  `Qt6::OpenGLWidgets` as `REQUIRED`. Rebuild qtbase from source once and
  forget about it.
- `media-libs/gstreamer` + `media-libs/gst-plugins-base` are needed *even if
  you do not want the GStreamer backend*, because
  `host/backend/gstreamerbackendhandler.h` includes `<gst/gst.h>` and
  `<gst/app/gstappsink.h>` unconditionally and AUTOMOC compiles that header
  into `mocs_compilation.cpp`. `-DUSE_GSTREAMER=OFF` does not avoid it.
  On Gentoo this drags in `pango → freetype[harfbuzz]`; if portage complains,
  `echo 'media-libs/freetype harfbuzz png' >> /etc/portage/package.use/openterfaceqt`.
- `media-plugins/gst-plugins-v4l2` and `media-plugins/gst-plugins-jpeg` are
  **run-time** dependencies of the GStreamer backend — they provide `v4l2src`
  and `jpegdec`. Neither the build nor the link needs them, so nothing fails at
  install time; the symptom appears later as a colour-bar picture. See
  [GStreamer backend shows colour bars](#gstreamer-backend-shows-colour-bars-instead-of-the-target-screen).

### 2. Configure

```bash
cd Openterface_QT
cmake -S . -B build \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=/usr \
    -DOPENTERFACE_BUILD_STATIC=OFF \
    -DBUILD_SHARED_LIBS=ON \
    -DUSE_SHARED_FFMPEG=ON \
    -DFFMPEG_PREFIX=/usr \
    -DUSE_GSTREAMER=ON \
    -DENABLE_QT_DEPLOY=OFF \
    -DCMAKE_SUPPRESS_REGENERATION=ON
```

Note the absence of `-DGSTREAMER_PREFIX`: do **not** pass it on Gentoo. See the
last row of the table below.

Why each non-obvious flag:

| Flag | Why |
|---|---|
| `OPENTERFACE_BUILD_STATIC=OFF`, `USE_SHARED_FFMPEG=ON`, `FFMPEG_PREFIX=/usr` | Without them CMake looks for a static FFmpeg at `/opt/ffmpeg/lib/libavdevice.a` — the Windows packaging path — and configuration fails with `FFmpeg not found`. |
| `USE_GSTREAMER=ON` | The GStreamer headers are included unconditionally (see above), so the backend is compiled in. Turning it off changes nothing at build time and only removes a fallback path. Because the backend is always there and selectable at the next start from `--backend` or the *Preferences → Video → Media Backend* combo, its plugins are run-time dependencies, not optional extras. |
| `CMAKE_SUPPRESS_REGENERATION=ON` | CMake ≥ 4.3 against Qt ≥ 6.11 can enter a `regenerate-during-build` loop: every ninja invocation re-runs CMake and the build sits at `[0/46]` for tens of minutes without compiling anything. This flag stops it. |
| `ENABLE_QT_DEPLOY=OFF` | Skips windeployqt-style deployment, which is meaningless on Gentoo. |
| *(no `GSTREAMER_PREFIX`)* | `cmake/GStreamer.cmake` treats an existing prefix as a manual installation and looks for `${prefix}/lib/libgst*.so` only. Gentoo keeps them in `/usr/lib64`, so passing `-DGSTREAMER_PREFIX=/usr` links without `libgstvideo` and the build dies at link time with `undefined reference to gst_video_overlay_set_window_handle`. Leaving the prefix unset falls through to `pkg-config`, which resolves the correct paths. |

### 3. Build and install

```bash
cmake --build build -j"$(nproc)"
sudo cmake --install build

# udev rules — the same file the Arch/RPM/DEB packaging uses
sudo install -Dm644 packaging/openterfaceqt-udev.rules \
    /usr/lib/udev/rules.d/99-openterfaceqt.rules
sudo udevadm control --reload-rules && sudo udevadm trigger
```

`cmake --install` handles the binary, the desktop entry and the icon. It does
**not** install the AppStream metainfo, the translations, or the udev rules:

```bash
sudo install -Dm644 packaging/com.openterface.openterfaceQT.metainfo.xml \
    /usr/share/metainfo/com.openterface.openterfaceQT.metainfo.xml
# only if lrelease (dev-qt/qttools[linguist]) was available at build time
[ -d build/translations ] && sudo mkdir -p /usr/share/openterfaceQT/translations \
    && sudo cp build/translations/*.qm /usr/share/openterfaceQT/translations/
```

## The one USE flag that decides whether video works

`dev-qt/qtmultimedia` **must** be built with `USE=v4l`. Without it, Qt's
`libffmpegmediaplugin.so` contains no V4L2 camera backend at all — the
`QV4L2Camera` class is not compiled in — so `QMediaDevices::videoInputs()`
returns an empty list no matter how healthy the kernel, `/dev/video0` and
FFmpeg are. The application then logs:

```
[opf.device.linux]  Found complete "Gen1" device with port chain: "1-1"
    serial: /dev/ttyUSB0  hid: /dev/hidraw0  camera: /dev/video0
[opf.ui.camera]     Found 0 available camera devices
[HOTPLUG-CAM]       Could not find matching Qt camera device for port chain "1-1" checked 0 camera(s)
[HOTPLUG-CAM]       Camera connect attempt 1 / 4 … 4 / 4 … 1 / 4 …
```

and retries forever with no picture. Note what makes this confusing: udev sees
the camera, the serial port and the HID node fine, and `ffmpeg` can capture
frames, so everything *below* Qt looks healthy.

Check whether your Qt has the backend:

```bash
# Gentoo installs the Qt tools under /usr/lib64/qt6/bin, which is not in PATH
strings /usr/lib64/qt6/plugins/multimedia/libffmpegmediaplugin.so \
    | grep -ic 'v4l2\|video4linux'     # ~20 with v4l, 1 without (and that one is _v4l2m2m)
strings /usr/lib64/qt6/plugins/multimedia/libffmpegmediaplugin.so | grep -c QV4L2Camera
grep -o v4l /var/db/pkg/dev-qt/qtmultimedia-*/USE
```

Fix:

```bash
echo 'dev-qt/qtmultimedia v4l' >> /etc/portage/package.use/openterfaceqt
emerge --oneshot media-libs/libv4l dev-qt/qtmultimedia
```

OpenterfaceQT does not need rebuilding — the multimedia plugin is loaded at
runtime. After the rebuild, video appears immediately (first frame in well
under a second on a Mini-KVM at 1920x1080).

## Switching the media backend

`ffmpeg` is the default. On a release build there are two ways to change it, and
neither takes effect inside the running process:

```bash
openterfaceQT --backend gstreamer    # for one launch; the choice is persisted
```

or *Preferences* (`Ctrl+P`) → *Video* → **Media Backend**. The combo writes the
same `[video] mediaBackend` key and carries its own warning underneath:
*"Changing media backend requires application restart to take effect."* Quit
and start the application again.

0.5.34 cannot switch while it runs: that tree has no
`CameraManager::switchBackend()`, and the installed binary contains no such
symbol (`nm -DC /usr/bin/openterfaceQT | grep -c switchBackend` → `0`).

### Live switching on the `main` branch (9999)

`main` adds `CameraManager::switchBackend()` and exposes it as the MCP tool
`video_backend_set`. It persists the choice, remembers the *resolution* the
running backend negotiated, stops capture, recreates the handler, re-attaches
the pane and restarts capture on the same device — no restart of the
application. On Gentoo amd64 with a Mini-KVM streaming 1024x768@60:

| direction | `video_backend_set` call | first frame after the call |
|---|---|---|
| ffmpeg → gstreamer | 1.49–1.51 s | 1.51–1.57 s |
| gstreamer → ffmpeg | 0.44–0.48 s | 0.50–0.54 s |

Six back-to-back switches left no stale handler, no crash and no broken serial
link (`ttyUSB0@9600` stayed up), and the GStreamer pipeline kept the device size
(`Creating GStreamer pipeline ... resolution: 1024 x 768 framerate: 0`, logged
right after `Preserving capture resolution across the switch: QSize(1024, 768)`)
instead of falling back to its built-in 1280x720 default.

Only the size is carried over, never the framerate. The framerate the old
backend reports is a *measurement* (FFmpeg counts frames over a 5 s window), not
a mode the camera advertises, and any guessed value (30, or the measured 59) can
be an interval the device does not offer at that size. Pinning it into
`image/jpeg,...,framerate=N/1` then leaves the sink waiting for a first buffer
forever: the pipeline reports `PLAYING`/`ASYNC`, `v4l2src` never delivers, and
the switch costs a 4 s wait, a retry and a rollback (8.9–11 s).

A switch therefore passes framerate **0**, which means "pin nothing": the caps
carry only the size and the device keeps the interval it already streams. After
the pipeline starts, `updateNegotiatedModeFromPipeline()` reads the negotiated
caps back from `v4l2src`, so `capture_*` / `capture_fps` report what is really
running instead of what was requested. As a second safety net the 1 Hz health
check now also relaxes the caps when the pipeline stays `ASYNC` for four ticks;
previously only a `PLAYING` pipeline without buffers triggered that ladder, so a
stuck preroll could never recover on its own.

The same rule applies in `capture_mode=signal`. The rate the target reports over
HID (`Emitting resolution update - Width: 1920 Height: 1080 FPS: 59.99`)
describes the *source signal*, not the mode the capture bridge exposes: on the
same bridge at 1920x1080 `v4l2src` only offers `30/1`, so pinning the HID rate
makes the caps non-negotiable even though the size matches. Both branches now
pass 0 and only constrain the size — a cold start and a switch therefore behave
identically, which is what makes the failure mode below easy to misread as
"GStreamer works here, the switch does not".

The second half of the rollback was the first buffer itself. A bridge that is
already streaming when the new pipeline opens it delivers the *tail* of the frame
it is in the middle of, so the buffer does not start with the JPEG `SOI` marker
(`FF D8`) — `jpegdec` answers with `Failed to decode JPEG image` and the bus
error tears the pipeline down before a single frame is rendered. Dumping raw
buffers right after a stream restart shows exactly one such buffer followed by
complete frames (`28 00 a2 80 0a …`, then `ff d8 ff db 00 43 …`). `max-errors`
cannot help: it is deprecated, and on GStreamer 1.20.3 `-1` still lets the error
reach the bus. `GStreamerBackendHandler` therefore installs a buffer probe on the
`v4l2src` source pad *before* the pipeline goes to `PLAYING` — the bad buffer is
the very first one — resolves the caps on that first buffer and drops anything
that does not start with `FF D8`. The log prints
`Dropping truncated MJPEG buffer without SOI marker` (at most ten times) when it
does so.

Note that `--mcp-start` alone starts the **stdio** transport on this branch; the
SSE endpoint used by the example below needs the port as well:

```bash
openterfaceQT --mcp-start --mcp-sse-port 8080
```

```jsonc
// tools/call video_backend_get
{"active": "ffmpeg", "configured": "ffmpeg", "supported": ["ffmpeg", "gstreamer"],
 "capture_mode": "auto",
 "signal_width": 1024, "signal_height": 768,        // mode the target sends (HID)
 "capture_width": 1920, "capture_height": 1080,    // mode opened on the device
 "frame_width": 1920, "frame_height": 1080,        // size delivered to the pane
 "streaming": true, "has_frame": true}

// tools/call video_backend_set
{"backend": "gstreamer"}
→ {"active": "gstreamer", "configured": "gstreamer", "switched": true, "has_frame": true}
```

Three sizes are reported and they are not interchangeable:

| field | meaning |
|---|---|
| `signal_width`/`signal_height` | the mode the target actually sends, read from the KVM's HID timing report. On a 1024x768 target this stays 1024x768 whatever the backend does |
| `capture_width`/`capture_height` | the mode the active backend opened on `/dev/video0` |
| `frame_width`/`frame_height` | the `QImage` handed to the pane. GStreamer has already scaled it to the overlay (`videoscale`), FFmpeg passes the decoded frame through, so both differ from the other two in different situations |

In the default `capture_mode: "auto"` the two capture numbers disagree with the
signal on purpose: FFmpeg's direct path asks for the largest mode the device
offers (1920x1080 on the MS2109), so a 1024x768 target is captured as an upscale.
GStreamer cannot auto-detect and instead receives the mode preserved across the
switch, which is the signal mode (1024x768@60). See *Capture mode* below to make
FFmpeg behave the same way.

### Capture mode: `auto` vs `signal`

On a release build FFmpeg always requests the device maximum, which on a
Mini-KVM is 1920x1080 even when the target runs at 1024x768: the capture chip
upscales the picture, so you pay to decode a 1080p frame that carries no extra
detail. Set `[video] captureMode` to `signal` to capture at the target's own
mode instead:

```jsonc
// tools/call video_backend_set — mode only, backend stays as it is
{"capture_mode": "signal"}
→ {"active": "ffmpeg", "capture_mode": "signal", "capture_width": 1024, "capture_height": 768}

// both at once
{"backend": "gstreamer", "capture_mode": "signal"}
```

The equivalent in the settings file is `[video] captureMode=signal` in
`~/.config/Techxartisan/Openterface.conf`; `auto` is the default and keeps the
previous behaviour. Because the mode is applied when capture is opened, the MCP
call restarts capture even if the backend itself does not change.

On a launch the target's mode is unknown until the KVM reports it over HID, a
second or so after the camera opens, so the first capture always uses the device
maximum. In `signal` mode that report triggers one re-open with the correct mode
(`Capture mode 'signal': target is QSize(1024, 768) but capture runs at
QSize(1920, 1080) - re-opening capture`). If the device then fails to deliver
that mode, the app goes back to `auto` on its own rather than leaving a black
window.

`capture_fps` is measured over a 5 s window, not the value that was requested:
asking for 1080p@60 on this bridge yields 30 fps, and the report says 30.

`signal` is worth it mostly with GStreamer or on a slow host: 1024x768@60 is
both sharper (no upscale) and cheaper to decode than 1920x1080@30. A mode the
device cannot produce fails to open, in which case the previous mode is
restored and capture is re-opened so the picture comes back.

### Rejected values and rollback

Only the two backends this build can actually capture with are accepted, and the
check happens **before** anything is torn down or written to the settings file:

- an unknown name (`"v4l2"`) is rejected with `Unsupported backend ...`;
- a name that parses but has no capture path here (`"qtmultimedia"` — the legacy
  Qt handler has no V4L2 camera backend on a stock build) is rejected with
  `Backend 'qtmultimedia' is not available in this build (supported: ffmpeg,
  gstreamer)`;
- if a switch is accepted but capture does not come back within two 4 s windows,
  the previous backend is restored and the persisted key is rolled back with it,
  so the next launch still starts with a working picture.

The GUI path is unchanged in `main`: `VideoPage::onMediaBackendChanged()` only
stores `[video] mediaBackend`, so the combo still says a restart is required.
Live switching is reachable through the MCP/API path only.

## Kernel requirements

```text
CONFIG_USB_VIDEO_CLASS   (uvcvideo)   -> /dev/video0, the HDMI capture chip
CONFIG_USB_SERIAL_CH341  (ch341)      -> /dev/ttyUSB0, CH9329 keyboard/mouse bridge (Mini-KVM)
CONFIG_USB_ACM           (cdc_acm)    -> /dev/ttyACM0, CH32V208 companion (KVM-GO)
CONFIG_USB_HID           (usbhid)     -> /dev/hidraw*, MS2109 register access
CONFIG_SND_USB_AUDIO     (optional)   -> target microphone / audio passthrough
```

`uvcvideo` implies `VIDEO_DEV` and `VIDEO_V4L2`, so no separate check is
needed. The Gentoo dist-kernel (`sys-kernel/gentoo-kernel-bin`) has all of the
above built as modules.

If your root filesystem lives on a USB disk, as it may when you install Gentoo
next to another system, keep `usb-storage` and `uas` in the initramfs — with
`sys-kernel/installkernel` + dracut this is automatic.

## Device permissions

The ebuild installs `packaging/openterfaceqt-udev.rules`, which grants access
through `TAG+="uaccess"` + `RUN{builtin}+="uaccess"`. That mechanism needs
logind or elogind; on a plain OpenRC system without either it is a no-op and
you have to use groups instead:

```bash
usermod -aG usb,dialout,uucp "$USER"   # usb: hidraw, dialout: ttyUSB/ttyACM, uucp: lock file
```

`uucp` is not about the device node itself: `QSerialPort` creates a lock file
`/run/lock/LCK..ttyUSB0` before opening the port, and Gentoo ships `/run/lock`
as `root:uucp 0775`. Without that group the serial connection fails with
`Permission error while locking the device`, which reads like a device
permission problem but is not — see
[the serial lock entry](#permission-error-while-locking-the-device-on-the-serial-port).

Log out and back in, then re-plug the device. The IDs covered are
`534d:2109` (Mini-KVM capture), `345f:2109` and `345f:2132` (KVM-GO capture),
`1a86:7523` (CH9329) and `1a86:fe0c` (CH32V208).

## Verify the installation

```bash
# binary and library dependencies
which openterfaceQT && ldd "$(which openterfaceQT)" | grep -c 'not found'   # expect 0

# devices
lsusb | grep -Ei '534d|345f|1a86'
ls /dev/video* /dev/ttyUSB* /dev/ttyACM* /dev/hidraw*

# headless smoke test
QT_QPA_PLATFORM=offscreen timeout 15 openterfaceQT 2>&1 | grep -E 'camera devices|first frame'
# expect: Found 1 available camera devices … delivered its first frame

# GStreamer backend only: the elements its primary pipeline needs
gst-inspect-1.0 v4l2src >/dev/null && gst-inspect-1.0 jpegdec >/dev/null && echo "gst ok"
```

## Troubleshooting

### `gst/gst.h: No such file or directory`

`media-libs/gstreamer` and `media-libs/gst-plugins-base` are missing. They are
required regardless of `USE_GSTREAMER` (see above). Install them, then wipe the
build directory — CMake caches the failed probe:

```bash
rm -rf build
cmake -S . -B build # same options as above
```

### Build hangs at `[0/46]` with no compiler running

CMake ≥ 4.3 + Qt ≥ 6.11 regeneration loop. Add
`-DCMAKE_SUPPRESS_REGENERATION=ON` and re-run. With portage, if a later stage
re-triggers it, put the flag in `/etc/portage/env/qt-noregen.conf`
(`MYCMAKEARGS="-DCMAKE_SUPPRESS_REGENERATION=ON"`) and reference that file from
`/etc/portage/package.env`.

### `FFmpeg not found` / `/opt/ffmpeg/lib/libavdevice.a`

CMake is looking for the Windows static bundle. Pass
`-DOPENTERFACE_BUILD_STATIC=OFF -DUSE_SHARED_FFMPEG=ON -DFFMPEG_PREFIX=/usr`.

### `undefined reference to gst_video_overlay_set_window_handle`

`GSTREAMER_PREFIX` was passed and points at a directory whose `/lib` has no
`libgst*.so` — on Gentoo that is any prefix, because the libraries are in
`/usr/lib64`. Remove `-DGSTREAMER_PREFIX` entirely and re-configure, so
`cmake/GStreamer.cmake` falls through to `pkg-config`.

### `Found 0 available camera devices` / no video picture

Almost always `dev-qt/qtmultimedia[-v4l]` — see
[the USE flag section](#the-one-use-flag-that-decides-whether-video-works).
Rule the layer below out first, in this order:

```bash
v4l2-ctl --list-devices                                     # does the kernel see it?
ffmpeg -f v4l2 -i /dev/video0 -frames:v 1 -f null -         # can ffmpeg capture?
strings /usr/lib64/qt6/plugins/multimedia/libffmpegmediaplugin.so | grep -ic v4l2   # can Qt enumerate?
```

A subtle one: `ffmpeg -devices` prints `DE video4linux2,v4l2 … output device`.
`DE` means the format supports demux *and* mux, so V4L2 capture input is
present; the "output device" wording misleads people into thinking only
recording is supported.

### GStreamer backend shows colour bars instead of the target screen

You switched to the GStreamer backend (`--backend gstreamer`, or *Preferences →
Video → Media Backend* followed by a restart — the combo only stores the
setting) and the window now shows the `videotestsrc` colour-bar pattern — a
stable picture at a healthy frame rate. The log explains
it, but at warning level and only in the first second:

```
[W][opf.backend.gstreamer.pipelinefactory] Primary pipeline parse failed: "no element \"v4l2src\""
[D][opf.backend.gstreamer.pipelinefactory] PipelineFactory: trying fallback pipeline "videotestsrc pattern=0 ..."
[D][opf.backend.gstreamer] Pipeline started successfully with sink: "xvimagesink"
[D][opf.backend.gstreamer] Realtime GStreamer FPS (last interval): 30
```

The fallback is a deliberate health path in the application, and it never
surfaces a message in the UI, so a missing plugin is indistinguishable from a
broken KVM unless you read the log. A stock Gentoo install only has
`media-libs/gstreamer` and `media-libs/gst-plugins-base` (the build needs those
headers), while `v4l2src` and `jpegdec` live in separate packages:

```bash
gst-inspect-1.0 v4l2src        # "No such element or plugin 'v4l2src'" = missing
gst-inspect-1.0 jpegdec
emerge -a media-plugins/gst-plugins-v4l2 media-plugins/gst-plugins-jpeg
```

After installing them and restarting the application, a working backend logs
the primary pipeline and the sink it settled on:

```
PipelineFactory: trying primary pipeline "v4l2src device=/dev/video0 ... ! jpegdec ! videoconvert ... ! xvimagesink ..."
PipelineFactory: primary pipeline created
Pipeline started successfully with sink: "xvimagesink"
```

`xvimagesink` is expected on Gentoo: no Qt6 GStreamer sink is packaged, so the
pipeline renders into an X window instead of a widget. The measured rate is
23–25 fps at 1920×1080, slightly below the FFmpeg backend, which stays the
default and is unaffected by any of this.

### `Permission denied` on `/dev/hidraw0` or `/dev/ttyUSB0`

`uaccess` did not apply (no logind/elogind, or you have not re-logged in).
Use the group approach above and confirm with `ls -l /dev/hidraw*`.

### `Permission error while locking the device` on the serial port

The application logs `Open port failure: Permission denied (Error: 2)` right
after `Found 1 available camera devices`, and the line above it says
`Permission error while locking the device`. This is **not** the device node:
opening `/dev/ttyUSB0` by hand works, because the failure happens on
`/run/lock/LCK..ttyUSB0` that `QSerialPort` writes before it opens the port.
Gentoo ships `/run/lock` as `root:uucp 0775`, so an unprivileged user needs the
`uucp` group:

```bash
usermod -aG uucp "$USER"                          # then log out and back in
sudo rm -f /run/lock/LCK..ttyUSB0                 # stale lock, left by a root run
ls -ld /run/lock                                  # expect root:uucp drwxrwxr-x
```

The stale lock matters if the application was ever started with `sudo`: the lock
file is created as `root` and a normal user cannot remove or replace it, so the
error survives the group change until the file is deleted.

### Serial port disappears right after boot (Ubuntu/Mint only)

`brltty` claims `1a86:7523` as a braille display. Not an issue on a stock
Gentoo install; the rules file contains a guard for dual-boot setups.

## Uninstallation

```bash
emerge --unmerge app-misc/openterfaceqt     # ebuild install
# or, for a manual install:
sudo rm /usr/bin/openterfaceQT \
        /usr/share/applications/com.openterface.openterfaceQT.desktop \
        /usr/share/icons/hicolor/256x256/apps/com.openterface.openterfaceQT.png \
        /usr/share/metainfo/com.openterface.openterfaceQT.metainfo.xml \
        /usr/lib/udev/rules.d/99-openterfaceqt.rules
sudo udevadm control --reload-rules
rm -rf ~/.config/Techxartisan          # settings, including the MCP SSE port
```

## See Also

- `docs/BUILD.md` — generic Linux/Windows build instructions
- `docs/archlinux_installation.md`, `docs/fedora_installation.md` — sibling distro guides
- `packaging/gentoo/README.md` — ebuild layout and open items for upstream
