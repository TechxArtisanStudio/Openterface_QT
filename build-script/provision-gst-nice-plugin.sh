#!/bin/bash
# Print a directory path that contains libgstnice.so and libgstsctp.so for bundling.
#
# GStreamer 1.20 webrtcbin requires:
#   - nicesrc/nicesink from the gstreamer1.0-nice plugin (libgstnice.so)
#   - sctpenc/sctpdec from the sctp plugin (libgstsctp.so), used for the WebRTC
#     data channel (input events). Without it the browser data channel stays in
#     "connecting" forever even though video works.
# Some build images only install libnice10 (the shared library) without the
# GStreamer plugins. When a plugin is not available on the build host we use
# the copies vendored in build-script/prebuilt/<arch>/, or download the matching
# Ubuntu 22.04 package and extract the plugin into a staging directory.
#
# Usage: dir=$(bash provision-gst-nice-plugin.sh [uname -m])
# Prints a directory path (never empty; prints /nonexistent-gst-nice on
# failure so callers can use it unconditionally in search-dir lists).

set -u

MACH="${1:-$(uname -m)}"
STAGING="/tmp/gst-nice-plugin-${MACH}"
FALLBACK="/nonexistent-gst-nice"
PLUGINS=(libgstnice.so libgstsctp.so)

fmt_log() { echo "provision-gst-nice-plugin: $*" >&2; }

have_all_plugins() {
    local p
    for p in "${PLUGINS[@]}"; do
        [ -e "${STAGING}/${p}" ] || return 1
    done
    return 0
}

if have_all_plugins; then
    echo "${STAGING}"
    exit 0
fi

mkdir -p "${STAGING}"

# Use copies already installed on the build host when possible.
for d in \
    "/usr/lib/${MACH}-linux-gnu/gstreamer-1.0" \
    "/usr/lib/gstreamer-1.0" \
    "/opt/gstreamer/lib/${MACH}-linux-gnu/gstreamer-1.0"; do
    for p in "${PLUGINS[@]}"; do
        if [ ! -e "${STAGING}/${p}" ] && [ -e "${d}/${p}" ]; then
            cp -L "${d}/${p}" "${STAGING}/${p}"
        fi
    done
done

case "${MACH}" in
    x86_64|amd64) PKG_ARCH=amd64; POOL=ubuntu; PORTS_BASE="http://archive.ubuntu.com/ubuntu" ;;
    aarch64|arm64) PKG_ARCH=arm64; POOL=ubuntu-ports; PORTS_BASE="http://ports.ubuntu.com/ubuntu-ports" ;;
    armv7l|armhf) PKG_ARCH=armhf; POOL=ubuntu-ports; PORTS_BASE="http://ports.ubuntu.com/ubuntu-ports" ;;
    *) fmt_log "unsupported architecture ${MACH}"; echo "${FALLBACK}"; exit 0 ;;
esac

# Fall back to the prebuilt plugins vendored in the repository. This keeps
# packaging working in build containers without network access.
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
for p in "${PLUGINS[@]}"; do
    if [ ! -e "${STAGING}/${p}" ] && [ -e "${SCRIPT_DIR}/prebuilt/${PKG_ARCH}/${p}" ]; then
        cp -L "${SCRIPT_DIR}/prebuilt/${PKG_ARCH}/${p}" "${STAGING}/${p}"
        fmt_log "staged ${p} from prebuilt/${PKG_ARCH}"
    fi
done
if have_all_plugins; then
    echo "${STAGING}"
    exit 0
fi

# Only libgstnice.so (gstreamer1.0-nice) still missing: try downloading the
# Ubuntu 22.04 package from mirrors and extracting the plugin.
if [ ! -e "${STAGING}/libgstnice.so" ]; then
    DEB_NAME="gstreamer1.0-nice_0.1.18-2_${PKG_ARCH}.deb"
    SUBDIR="pool/universe/libn/libnice"
    MIRROR_BASES=(
        "https://mirrors.tuna.tsinghua.edu.cn/${POOL}"
        "https://mirrors.ustc.edu.cn/${POOL}"
        "https://mirrors.aliyun.com/${POOL}"
        "http://mirrors.tuna.tsinghua.edu.cn/${POOL}"
        "http://mirrors.ustc.edu.cn/${POOL}"
        "http://mirrors.aliyun.com/${POOL}"
        "${PORTS_BASE}"
    )

    TMPDIR="$(mktemp -d)"
    TMPDEB="${TMPDIR}/${DEB_NAME}"
    downloaded=0
    dl_errors=""
    for base in "${MIRROR_BASES[@]}"; do
        url="${base}/${SUBDIR}/${DEB_NAME}"
        if command -v curl >/dev/null 2>&1; then
            if curl -fsSLk --connect-timeout 10 --max-time 90 -o "${TMPDEB}" "${url}" 2>/dev/null; then
                downloaded=1
                break
            fi
            dl_rc=$?
            dl_errors="${dl_errors} curl(${url})=${dl_rc}"
        elif command -v wget >/dev/null 2>&1; then
            if wget -q --no-check-certificate -T 15 -t 1 -O "${TMPDEB}" "${url}" >/dev/null 2>&1; then
                downloaded=1
                break
            fi
            dl_rc=$?
            dl_errors="${dl_errors} wget(${url})=${dl_rc}"
        else
            dl_errors="${dl_errors} no-curl-or-wget"
            break
        fi
    done

    if [ "${downloaded}" != "1" ] && command -v python3 >/dev/null 2>&1; then
        for base in "${MIRROR_BASES[@]}"; do
            url="${base}/${SUBDIR}/${DEB_NAME}"
            if python3 - "${url}" "${TMPDEB}" 2>/dev/null <<'PY'
import ssl, sys, urllib.request
url, out = sys.argv[1], sys.argv[2]
ctx = ssl._create_unverified_context()
with urllib.request.urlopen(url, timeout=30, context=ctx) as r, open(out, "wb") as f:
    f.write(r.read())
PY
            then
                downloaded=1
                break
            fi
            dl_rc=$?
            dl_errors="${dl_errors} python(${url})=${dl_rc}"
        done
    fi

    if [ "${downloaded}" = "1" ]; then
        mkdir -p "${TMPDIR}/extract"
        extracted=0
        if command -v dpkg-deb >/dev/null 2>&1; then
            if dpkg-deb -x "${TMPDEB}" "${TMPDIR}/extract" >/dev/null 2>&1; then
                extracted=1
            fi
        fi
        if [ "${extracted}" != "1" ] && command -v python3 >/dev/null 2>&1; then
            if python3 - "${TMPDEB}" "${TMPDIR}/extract" 2>/dev/null <<'PY'
import io, os, sys, tarfile

deb_path, out_dir = sys.argv[1], sys.argv[2]
with open(deb_path, "rb") as f:
    data = f.read()
if data[:8] != b"!<arch>\n":
    sys.exit(1)
pos = 8
while pos + 60 <= len(data):
    header = data[pos:pos + 60]
    pos += 60
    name = header[0:16].decode("ascii", "replace").strip().rstrip("/")
    try:
        size = int(header[48:58].decode("ascii").strip())
    except ValueError:
        sys.exit(1)
    body = data[pos:pos + size]
    pos += size + (size & 1)
    if name.startswith("data.tar"):
        with tarfile.open(fileobj=io.BytesIO(body), mode="r:*") as tf:
            members = [m for m in tf.getmembers() if m.name.endswith("libgstnice.so")]
            for m in members:
                tf.extract(m, out_dir)
        break
PY
            then
                extracted=1
            fi
        fi
        if [ "${extracted}" != "1" ] && command -v ar >/dev/null 2>&1 && command -v tar >/dev/null 2>&1; then
            for member in data.tar.zst data.tar.xz data.tar.gz data.tar.bz2 data.tar; do
                case "${member}" in
                    *.zst) tar_cmd=(tar --zstd -x -C "${TMPDIR}/extract") ;;
                    *.xz) tar_cmd=(tar -xJ -C "${TMPDIR}/extract") ;;
                    *.gz) tar_cmd=(tar -xz -C "${TMPDIR}/extract") ;;
                    *.bz2) tar_cmd=(tar -xj -C "${TMPDIR}/extract") ;;
                    *) tar_cmd=(tar -x -C "${TMPDIR}/extract") ;;
                esac
                if ar p "${TMPDEB}" "${member}" 2>/dev/null | "${tar_cmd[@]}" >/dev/null 2>&1; then
                    extracted=1
                    break
                fi
            done
        fi
        if [ "${extracted}" = "1" ]; then
            found="$(find "${TMPDIR}/extract" -name 'libgstnice.so' -print -quit 2>/dev/null || true)"
            if [ -n "${found}" ]; then
                cp -L "${found}" "${STAGING}/libgstnice.so"
                fmt_log "staged libgstnice.so from ${DEB_NAME}"
            fi
        fi
    else
        fmt_log "failed to download ${DEB_NAME} from all mirrors:${dl_errors}"
    fi
    rm -rf "${TMPDIR}"
fi

if have_all_plugins; then
    echo "${STAGING}"
    exit 0
fi

fmt_log "could not stage all GStreamer WebRTC plugins (${PLUGINS[*]})"
echo "${FALLBACK}"
exit 0
