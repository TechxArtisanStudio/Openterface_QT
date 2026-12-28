# Gentoo packaging for OpenterfaceQT

A local ebuild — not part of the Gentoo tree yet. It is versioned here so the
Gentoo path cannot drift away from the Arch/RPM/DEB packaging.

```
packaging/gentoo/
└── app-misc/openterfaceqt/
    ├── metadata.xml
    ├── openterfaceqt-0.5.34.ebuild    # pinned to tag v0.5.34
    └── openterfaceqt-9999.ebuild      # main branch, git-r3
```

Installation is covered step by step in
[docs/gentoo_installation.md](../../docs/gentoo_installation.md). Short version:
register this directory as an overlay, run `ebuild … manifest` for the release
ebuild, then `emerge app-misc/openterfaceqt`.

## Design notes

**`dev-qt/qtmultimedia:6[ffmpeg,v4l]` is a hard dependency, on purpose.**
Without `USE=v4l`, Qt's `libffmpegmediaplugin.so` is built without its V4L2
camera backend: `QMediaDevices::videoInputs()` returns an empty list and the
application reports `Found 0 available camera devices` while retrying
`Camera connect attempt 1 / 4` forever. The kernel, `/dev/video0` and ffmpeg are
all fine in that state, which is what makes it hard to diagnose. Declaring the
use-dependency in `RDEPEND` makes the broken combination uninstallable instead
of merely documented.

**udev rules come from the repository, not from `files/`.**
`src_install` calls `udev_dorules "${S}/packaging/openterfaceqt-udev.rules"` —
the same file the Arch, RPM and DEB packaging install. One source of truth, no
second copy in `FILESDIR` that can silently go stale.

**GStreamer is always enabled.** `host/backend/gstreamerbackendhandler.h`
includes `<gst/gst.h>` and `<gst/app/gstappsink.h>` unconditionally, and AUTOMOC
compiles that header into `mocs_compilation.cpp`, so
`-DUSE_GSTREAMER=OFF` does not remove the dependency — it only removes a
fallback backend while still requiring the headers. `media-libs/gstreamer` and
`media-libs/gst-plugins-base` are therefore in `RDEPEND`.

**The GStreamer plugins are run-time dependencies, not optional extras.** The
backend is always compiled in and can be selected from `--backend` or
*Preferences → Video → Media Backend* (effective on the next start), so
`media-plugins/gst-plugins-v4l2` (`v4l2src`)
and `media-plugins/gst-plugins-jpeg` (`jpegdec`) belong in `RDEPEND`. They are
easy to leave out because the build and link succeed without them: the primary
pipeline then fails at parse time (`no element "v4l2src"`) and the backend
silently falls back to `videotestsrc`, showing colour bars at 30 fps while the
log still says `Pipeline started successfully`.

**The 9999 build switches backend without a restart, and that path is
guarded.** `main` has `CameraManager::switchBackend()`, exposed as the MCP tool
`video_backend_set` (start with `--mcp-start --mcp-sse-port 8080`; the flag
alone only opens the stdio transport). A switch takes 0.4–1.6 s on this
hardware. Names this build cannot capture with — including `qtmultimedia`,
which `parseBackendType()` accepts as a legacy value — are rejected *before*
capture is torn down or the preference is written, and a switch whose capture
does not come back is rolled back to the previous backend together with the
persisted key. The *Preferences* combo is unchanged and still only stores the
setting.

**`video/captureMode` picks between the device maximum and the target's
mode.** `auto` (default) is the historic behaviour: FFmpeg opens the largest
mode the device offers, so a 1024x768 target is captured as a 1920x1080 upscale
by the bridge. `signal` opens the mode reported over HID instead, which is
sharper and cheaper to decode. Set it through `video_backend_set
{"capture_mode": "signal"}` or `[video] captureMode=signal`; it restarts capture
even when the backend stays the same. `video_backend_get` therefore reports
`signal_width` (what the target sends), `capture_width` (what the backend opened)
and `frame_width` (what reaches the pane) separately — they are three different
numbers and conflating them is how the 1024x768/1920x1080 confusion starts.

**`GSTREAMER_PREFIX` is intentionally not set.** `cmake/GStreamer.cmake` treats
any existing prefix as a manual installation and searches only
`${prefix}/lib/libgst*.so`. Gentoo installs into `/usr/lib64`, so
`-DGSTREAMER_PREFIX=/usr` links without `libgstvideo` and the build dies with
`undefined reference to gst_video_overlay_set_window_handle`. With the prefix
unset, the script falls through to `pkg-config`, which resolves the right paths.

**`CMAKE_SUPPRESS_REGENERATION=ON` is required.** CMake ≥ 4.3 against Qt ≥ 6.11
otherwise loops in `regenerate-during-build`: every ninja invocation re-runs
CMake and the build sits at `[0/46]` without producing objects.

**Translations are optional.** `lrelease` lives in `dev-qt/qttools[linguist]`,
which CMake treats as optional. Without it the build produces no `.qm` files and
the ebuild skips them. Add the dependency locally if you want translated UI.

## Open items before this could go to the Gentoo tree

- `uaccess` only works with logind/elogind. On plain OpenRC the rules are a
  no-op and users need `usermod -aG usb,dialout,uucp` — `uucp` because
  `QSerialPort` writes `/run/lock/LCK..ttyUSB0` and Gentoo ships `/run/lock` as
  `root:uucp`. Either ship a group-based rule variant behind a USE flag, or
  document the group fallback (currently in `pkg_postinst`).
- No kernel `CONFIG_CHECK`: the three modules that can genuinely be missing are
  `USB_VIDEO_CLASS`, `USB_SERIAL_CH341` and `USB_ACM`, but a `linux-info`
  check would fail on systems without configured kernel sources. They are
  listed in `pkg_postinst` output instead.
- Version scheme: upstream tags are `v0.5.34` while the application reports
  `0.5.34.336`. The ebuild follows the tag.
