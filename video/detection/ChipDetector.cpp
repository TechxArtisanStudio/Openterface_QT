// ChipDetector.cpp  platform-specific VID/PID detection and chip factory.
//
// Detection strategy:
//   Windows : parse VID/PID tokens from the HID device path string.
//   Linux   : walk the sysfs tree from the hidraw device node; fall back to
//             path string matching if sysfs is unavailable.

#include "ChipDetector.h"
#include "../../video/ChipControllerAdapter.h"
// videohid.h is included here (not in the header) because Ms2130sChip's
// constructor takes a VideoHid*  a Phase 1 compromise until the Windows
// synchronous flash handle is moved into the platform transport layer.
#include "../videohid.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include "log/opflogging.h"

// Reuse the HID detect logging category defined in videohid.cpp.
Q_DECLARE_LOGGING_CATEGORY(log_hid_detect)

// 
//  detect()
// 
//
//  detect()
//
VideoChipType ChipDetector::detect(const QString& devicePath, const QString& portChain)
{
    // Core does the VID/PID + path matching; ChipControllerAdapter keeps the
    // legacy platform fallbacks (recovery mode 345F:0001, Linux sysfs walk).
    switch (ChipControllerAdapter::detect(devicePath)) {
    case OP_VIDEO_CHIP_MS2130S: return VideoChipType::MS2130S;
    case OP_VIDEO_CHIP_MS2109S: return VideoChipType::MS2109S;
    case OP_VIDEO_CHIP_MS2109:  return VideoChipType::MS2109;
    default:                    return VideoChipType::UNKNOWN;
    }

}

// 
//  createChip()
// 
std::unique_ptr<VideoChip> ChipDetector::createChip(VideoChipType type,
                                                      IHIDTransport* transport)
{
    switch (type) {
    case VideoChipType::MS2130S:
        return std::make_unique<Ms2130sChip>(transport);
    case VideoChipType::MS2109S:
        return std::make_unique<Ms2109sChip>(transport);
    case VideoChipType::MS2109:
        return std::make_unique<Ms2109Chip>(transport);
    default:
        return nullptr;
    }
}
