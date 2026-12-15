#include "ChipRegisterAdapter.h"

#include <cstring>

#include <QLoggingCategory>

Q_LOGGING_CATEGORY(log_chip_reg, "opf.video.chipregister")

ChipRegisterAdapter::~ChipRegisterAdapter()
{
    close();
}

bool ChipRegisterAdapter::open(const QString &hidPath, op_video_chip_kind_t kindHint)
{
    close();

    if (hidPath.isEmpty()) {
        return false;
    }

    op_device_info_t dev;
    op_device_info_init(&dev);
    const QByteArray pathUtf8 = hidPath.toUtf8();
    std::strncpy(dev.hid_path, pathUtf8.constData(), sizeof(dev.hid_path) - 1);
    dev.chip_hint = static_cast<uint32_t>(kindHint);

    if (op_hid_device_session_create(&dev, &m_session) != OP_STATUS_OK || m_session == nullptr) {
        qCWarning(log_chip_reg) << "HID session create failed for" << hidPath;
        m_session = nullptr;
        return false;
    }
    if (op_hid_device_session_open(m_session) != OP_STATUS_OK) {
        qCWarning(log_chip_reg) << "HID session open failed for" << hidPath;
        op_hid_device_session_destroy(m_session);
        m_session = nullptr;
        return false;
    }
    if (op_video_chip_controller_create(m_session, &m_controller) != OP_STATUS_OK
        || m_controller == nullptr) {
        op_hid_device_session_destroy(m_session);
        m_session = nullptr;
        m_controller = nullptr;
        return false;
    }
    qCDebug(log_chip_reg) << "HID session + chip controller ready for" << hidPath;
    return true;
}

void ChipRegisterAdapter::close()
{
    if (m_controller != nullptr) {
        op_video_chip_controller_destroy(m_controller);
        m_controller = nullptr;
    }
    if (m_session != nullptr) {
        if (op_hid_device_session_is_open(m_session)) {
            op_hid_device_session_close(m_session);
        }
        op_hid_device_session_destroy(m_session);
        m_session = nullptr;
    }
}

bool ChipRegisterAdapter::isOpen() const
{
    return m_session != nullptr && op_hid_device_session_is_open(m_session) != 0;
}

op_video_chip_kind_t ChipRegisterAdapter::detect()
{
    op_video_chip_kind_t kind = OP_VIDEO_CHIP_UNKNOWN;
    if (m_controller == nullptr) {
        return OP_VIDEO_CHIP_UNKNOWN;
    }
    if (op_video_chip_controller_detect(m_controller, &kind) != OP_STATUS_OK) {
        return OP_VIDEO_CHIP_UNKNOWN;
    }
    return kind;
}

bool ChipRegisterAdapter::readRegister(uint16_t address, uint8_t *outValue)
{
    if (m_controller == nullptr || outValue == nullptr) {
        return false;
    }
    return op_video_chip_controller_read_register(m_controller, address, outValue) == OP_STATUS_OK;
}

bool ChipRegisterAdapter::writeRegister(uint16_t address, uint8_t value)
{
    if (m_controller == nullptr) {
        return false;
    }
    return op_video_chip_controller_write_register(m_controller, address, value) == OP_STATUS_OK;
}

bool ChipRegisterAdapter::registerSet(op_video_chip_register_set_t *out)
{
    if (m_controller == nullptr || out == nullptr) {
        return false;
    }
    return op_video_chip_controller_get_register_set(m_controller, out) == OP_STATUS_OK;
}
