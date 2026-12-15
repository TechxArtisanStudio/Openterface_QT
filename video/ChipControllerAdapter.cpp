#include "ChipControllerAdapter.h"

#include <cstring>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>

Q_LOGGING_CATEGORY(log_chip_adapter, "opf.video.chipdetect")

namespace {

op_video_chip_kind_t detectFromCorePath(const QString &devicePath)
{
    op_device_info_t dev;
    op_device_info_init(&dev);
    const QByteArray utf8 = devicePath.toUtf8();
    std::strncpy(dev.hid_path, utf8.constData(), sizeof(dev.hid_path) - 1);
    return op_video_chip_detect_from_device(&dev);
}

#ifdef _WIN32
bool pathHasVidPid(const QString &path, const QString &vid, const QString &pid)
{
    const QString vidTag = QStringLiteral("vid_") + vid;
    const QString pidTag = QStringLiteral("pid_") + pid;
    return (path.contains(vidTag, Qt::CaseInsensitive) || path.contains(vid, Qt::CaseInsensitive))
        && (path.contains(pidTag, Qt::CaseInsensitive) || path.contains(pid, Qt::CaseInsensitive));
}
#endif

// Legacy fallbacks not covered by Core: recovery/DFU 345F:0001 and the Linux
// sysfs walk (an hidraw node name alone carries no VID/PID tokens).
op_video_chip_kind_t detectLegacy(const QString &devicePath)
{
#ifdef _WIN32
    if (pathHasVidPid(devicePath, QLatin1String("345F"), QLatin1String("0001"))) {
        qCDebug(log_chip_adapter) << "MS2130S recovery/DFU mode (345F:0001)";
        return OP_VIDEO_CHIP_MS2130S;
    }
#elif defined(__linux__)
    {
        QString hidrawName = devicePath;
        if (hidrawName.startsWith(QLatin1String("/dev/"))) {
            hidrawName = QFileInfo(hidrawName).fileName();
        }

        QString sysBase = QStringLiteral("/sys/class/hidraw/") + hidrawName + QStringLiteral("/device");
        QString cur = QFileInfo(sysBase).canonicalFilePath();
        if (cur.isEmpty()) {
            cur = sysBase;
        }

        for (int up = 0; up < 6 && !cur.isEmpty(); ++up) {
            const QString vidFile = cur + QStringLiteral("/idVendor");
            const QString pidFile = cur + QStringLiteral("/idProduct");

            if (QFile::exists(vidFile) && QFile::exists(pidFile)) {
                auto readHex = [](const QString &path) -> QString {
                    QFile f(path);
                    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
                        return {};
                    }
                    return QString::fromUtf8(f.readAll())
                        .trimmed()
                        .remove(QLatin1String("0x"), Qt::CaseInsensitive)
                        .toUpper();
                };
                const QString vid = readHex(vidFile);
                const QString pid = readHex(pidFile);
                qCDebug(log_chip_adapter) << "sysfs:" << cur << "vid=" << vid << "pid=" << pid;

                if (vid == QLatin1String("345F") && pid == QLatin1String("2132")) return OP_VIDEO_CHIP_MS2130S;
                if (vid == QLatin1String("345F") && pid == QLatin1String("0001")) return OP_VIDEO_CHIP_MS2130S;
                if (vid == QLatin1String("345F") && pid == QLatin1String("2109")) return OP_VIDEO_CHIP_MS2109S;
                if (vid == QLatin1String("534D") && pid == QLatin1String("2109")) return OP_VIDEO_CHIP_MS2109;
            }
            const QString parent = QFileInfo(cur).dir().path();
            if (parent == cur || parent.isEmpty()) {
                break;
            }
            cur = parent;
        }

        if (devicePath.contains(QLatin1String("345F"), Qt::CaseInsensitive)
            && devicePath.contains(QLatin1String("2132"), Qt::CaseInsensitive)) {
            return OP_VIDEO_CHIP_MS2130S;
        }
        if (devicePath.contains(QLatin1String("345F"), Qt::CaseInsensitive)
            && devicePath.contains(QLatin1String("0001"), Qt::CaseInsensitive)) {
            return OP_VIDEO_CHIP_MS2130S;
        }
        if (devicePath.contains(QLatin1String("345F"), Qt::CaseInsensitive)
            && devicePath.contains(QLatin1String("2109"), Qt::CaseInsensitive)) {
            return OP_VIDEO_CHIP_MS2109S;
        }
        if (devicePath.contains(QLatin1String("534D"), Qt::CaseInsensitive)
            && devicePath.contains(QLatin1String("2109"), Qt::CaseInsensitive)) {
            return OP_VIDEO_CHIP_MS2109;
        }
    }
#endif
    return OP_VIDEO_CHIP_UNKNOWN;
}

} // namespace

op_video_chip_kind_t ChipControllerAdapter::detect(const QString &devicePath)
{
    if (devicePath.isEmpty()) {
        qCDebug(log_chip_adapter) << "empty device path";
        return OP_VIDEO_CHIP_UNKNOWN;
    }

    const op_video_chip_kind_t coreKind = detectFromCorePath(devicePath);
    if (coreKind != OP_VIDEO_CHIP_UNKNOWN) {
        qCDebug(log_chip_adapter) << "Core detected" << kindLabel(coreKind) << "for" << devicePath;
        return coreKind;
    }

    const op_video_chip_kind_t legacyKind = detectLegacy(devicePath);
    if (legacyKind != OP_VIDEO_CHIP_UNKNOWN) {
        qCDebug(log_chip_adapter) << "legacy fallback detected" << kindLabel(legacyKind)
                                  << "for" << devicePath;
        return legacyKind;
    }

    qCDebug(log_chip_adapter) << "unknown chip for path:" << devicePath;
    return OP_VIDEO_CHIP_UNKNOWN;
}

bool ChipControllerAdapter::registerSet(op_video_chip_kind_t kind,
                                        op_video_chip_register_set_t *out)
{
    return op_video_chip_get_register_set(kind, out) != 0;
}

const char *ChipControllerAdapter::kindLabel(op_video_chip_kind_t kind)
{
    return op_video_chip_kind_label(kind);
}
