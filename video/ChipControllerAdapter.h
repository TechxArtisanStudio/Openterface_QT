#ifndef CHIP_CONTROLLER_ADAPTER_H
#define CHIP_CONTROLLER_ADAPTER_H

#include <QString>

#include <openterface/chip.h>

/**
 * Video-chip identification backed by Openterface_Core.
 *
 * Core matches the USB path first; the legacy platform-specific fallbacks
 * (Windows path tokens incl. 345F:0001 recovery mode, Linux sysfs walk) are
 * kept here so behaviour is unchanged on every platform.
 */
class ChipControllerAdapter
{
public:
    /** Detect the video chip kind from a HID device path. */
    static op_video_chip_kind_t detect(const QString &devicePath);

    /** Core register-address table for the given chip kind. */
    static bool registerSet(op_video_chip_kind_t kind, op_video_chip_register_set_t *out);

    static const char *kindLabel(op_video_chip_kind_t kind);
};

#endif // CHIP_CONTROLLER_ADAPTER_H
