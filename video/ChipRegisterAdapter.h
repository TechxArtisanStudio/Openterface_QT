#ifndef CHIP_REGISTER_ADAPTER_H
#define CHIP_REGISTER_ADAPTER_H

#include <QString>

#include <openterface/chip.h>
#include <openterface/hid.h>

/**
 * Register-level access to the video chip through Openterface_Core:
 * a Core HID session (registered platform backend) + chip controller.
 *
 * Not wired into VideoHid yet — VideoHid keeps its legacy transport until the
 * migration is verified on hardware. Use this adapter for new call sites or
 * tests.
 */
class ChipRegisterAdapter
{
public:
    ChipRegisterAdapter() = default;
    ~ChipRegisterAdapter();

    ChipRegisterAdapter(const ChipRegisterAdapter &) = delete;
    ChipRegisterAdapter &operator=(const ChipRegisterAdapter &) = delete;

    /** Open a HID session for @p hidPath. @p kindHint may be UNKNOWN. */
    bool open(const QString &hidPath, op_video_chip_kind_t kindHint = OP_VIDEO_CHIP_UNKNOWN);
    void close();
    bool isOpen() const;

    op_video_chip_kind_t detect();
    bool readRegister(uint16_t address, uint8_t *outValue);
    bool writeRegister(uint16_t address, uint8_t value);
    bool registerSet(op_video_chip_register_set_t *out);

private:
    op_hid_device_session_t *m_session = nullptr;
    op_video_chip_controller_t *m_controller = nullptr;
};

#endif // CHIP_REGISTER_ADAPTER_H
