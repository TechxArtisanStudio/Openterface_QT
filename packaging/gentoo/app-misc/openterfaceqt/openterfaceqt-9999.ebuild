# Copyright 1999-2026 Gentoo Authors
# Distributed under the terms of the GNU General Public License v2

# Local ebuild (not in the Gentoo tree yet). See packaging/gentoo/README.md.
#
# The Qt multimedia backend is a hard run-time dependency with USE=v4l on
# purpose: with dev-qt/qtmultimedia[-v4l] the ffmpeg multimedia plugin is built
# without its V4L2 camera backend, QMediaDevices::videoInputs() returns an empty
# list and the application reports "Found 0 available camera devices" while
# retrying "Camera connect attempt 1 / 4" forever. Declaring [v4l] here makes
# that combination uninstallable.

EAPI=8

inherit cmake udev

DESCRIPTION="Control a target computer over USB with the Openterface Mini-KVM / KVM-GO"
HOMEPAGE="https://github.com/TechxArtisanStudio/Openterface_QT https://openterface.com"
if [[ ${PV} == 9999 ]]; then
	inherit git-r3
	EGIT_REPO_URI="https://github.com/TechxArtisanStudio/Openterface_QT.git"
else
	SRC_URI="https://github.com/TechxArtisanStudio/Openterface_QT/archive/refs/tags/v${PV}.tar.gz -> ${P}.tar.gz"
	KEYWORDS="~amd64 ~arm64"
	S="${WORKDIR}/Openterface_QT-${PV}"
fi

LICENSE="AGPL-3.0-only"
SLOT="0"

# GStreamer is always compiled in (see src_configure) and the backend is
# selectable at the next start (--backend, or Preferences -> Video -> Media
# Backend, which only stores the setting), so its libraries and plugins are
# genuine run-time dependencies.
# media-libs/gst-plugins-base supplies videoconvert and the ximagesink /
# xvimagesink sinks; media-plugins/gst-plugins-v4l2 supplies v4l2src and
# media-plugins/gst-plugins-jpeg supplies jpegdec. The two plugin packages are
# easy to forget because neither the build nor the link step needs them: without
# them the primary pipeline fails to parse with `no element "v4l2src"` and the
# backend silently falls back to videotestsrc, so the window shows colour bars
# at a healthy frame rate while the log still prints
# "Pipeline started successfully".
RDEPEND="
	dev-libs/glib:2
	dev-libs/libgudev
	dev-libs/libserialport
	dev-libs/libusb:=
	dev-qt/qtbase:6[concurrent,dbus,gui,network,opengl,widgets,xml]
	dev-qt/qtmultimedia:6[ffmpeg,v4l]
	dev-qt/qtserialport:6
	dev-qt/qtsvg:6
	media-libs/gst-plugins-base:1.0
	media-libs/gstreamer:1.0
	media-libs/libglvnd
	media-libs/libv4l
	media-plugins/gst-plugins-jpeg:1.0
	media-plugins/gst-plugins-v4l2:1.0
	media-video/ffmpeg:=
	virtual/libudev
	virtual/udev
	x11-libs/libX11
	x11-libs/libXi
	x11-libs/libXv
	x11-libs/libxcb
	x11-libs/libxkbcommon
"
DEPEND="${RDEPEND}"
BDEPEND="
	virtual/pkgconfig
"
# Translations need lrelease from dev-qt/qttools[linguist]. It is deliberately
# not a hard dependency: CMake treats Qt6LinguistTools as optional, so without
# it the build simply produces no .qm files and src_install skips them. Add
# dev-qt/qttools:6[linguist] to BDEPEND locally if you want translations.

src_configure() {
	local mycmakeargs=(
		-DCMAKE_BUILD_TYPE=Release
		# The Windows packaging path expects a static FFmpeg under
		# /opt/ffmpeg/lib/*.a. On Linux we always link the system libraries.
		-DOPENTERFACE_BUILD_STATIC=OFF
		-DBUILD_SHARED_LIBS=ON
		-DUSE_SHARED_FFMPEG=ON
		-DFFMPEG_PREFIX=/usr
		# Deliberately NOT setting GSTREAMER_PREFIX. cmake/GStreamer.cmake
		# treats a prefix that exists as a manual installation and looks for
		# ${prefix}/lib/libgst*.so only; on Gentoo those live in /usr/lib64, so
		# passing GSTREAMER_PREFIX=/usr silently links without libgstvideo and
		# the build dies on undefined gst_video_overlay_* symbols. Leaving the
		# prefix unset falls through to pkg-config, which gets it right.
		# host/backend/gstreamerbackendhandler.h includes <gst/gst.h>
		# unconditionally and AUTOMOC pulls it into mocs_compilation.cpp, so the
		# GStreamer headers are needed even with USE_GSTREAMER=OFF. Keep the
		# backend enabled instead of pretending otherwise.
		-DUSE_GSTREAMER=ON
		-DENABLE_QT_DEPLOY=OFF
		# CMake >= 4.3 against Qt >= 6.11 otherwise loops forever in
		# regenerate-during-build, rebuilding CMakeCache on every ninja run.
		-DCMAKE_SUPPRESS_REGENERATION=ON
	)
	cmake_src_configure
}

src_install() {
	cmake_src_install

	# Single source of truth for device permissions, shared with the Arch,
	# RPM and DEB packaging in this repository. Release tarballs up to v0.5.34
	# predate that shared file and only carry the Arch package's copy of it.
	local rules="${S}/packaging/openterfaceqt-udev.rules"
	[[ -f ${rules} ]] || rules="${S}/packaging/archlinux/openterfaceqt-udev.rules"
	# Same installed name as the Arch, RPM and DEB packages. The numeric
	# prefix matters: it has to sort after 85-brltty.rules for the brltty
	# guard at the bottom of the file to win.
	udev_newrules "${rules}" 99-openterfaceqt.rules

	# CMake installs the binary, desktop entry and icon only.
	insinto /usr/share/metainfo
	doins packaging/com.openterface.openterfaceQT.metainfo.xml
	if [[ -d ${BUILD_DIR}/translations ]]; then
		insinto /usr/share/openterfaceQT/translations
		doins "${BUILD_DIR}"/translations/*.qm
	fi
}

pkg_postinst() {
	udev_reload

	elog "The bundled udev rules grant access to the Openterface devices to the"
	elog "locally logged-in user through TAG+=\"uaccess\". That needs logind or"
	elog "elogind; on a plain OpenRC system without either, add the user to the"
	elog "usb, dialout and uucp groups instead:"
	elog "    usermod -aG usb,dialout,uucp <user>"
	elog ""
	elog "uucp is needed even when /dev/ttyUSB0 is already accessible: QSerialPort"
	elog "takes a lock file in /run/lock, which is root:uucp 0775 on Gentoo."
	elog "Kernel side, the following are required:"
	elog "    CONFIG_USB_VIDEO_CLASS  (uvcvideo)  -> /dev/video0"
	elog "    CONFIG_USB_SERIAL_CH341 (ch341)     -> /dev/ttyUSB0 (Mini-KVM)"
	elog "    CONFIG_USB_ACM          (cdc_acm)   -> /dev/ttyACM0 (KVM-GO)"
}
