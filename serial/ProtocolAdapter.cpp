#include "ProtocolAdapter.h"

#include <cstring>

#include <openterface/protocol_ch9329.h>

namespace {

constexpr int kMinPacketSize = 6;
constexpr uint8_t kHeader0 = 0x57;
constexpr uint8_t kHeader1 = 0xAB;
constexpr uint8_t kResponseBit = 0x80;

} // namespace

uint8_t ProtocolAdapter::checksum(const QByteArray &data)
{
    // Core's checksum helper sums every byte except the last one, so append a
    // padding byte to cover the whole input.
    QByteArray padded = data;
    padded.append('\0');
    return op_ch9329_checksum(reinterpret_cast<const uint8_t *>(padded.constData()),
                              padded.size());
}

QByteArray ProtocolAdapter::buildPacket(const QByteArray &commandData)
{
    QByteArray packet = commandData;
    packet.append(static_cast<char>(checksum(commandData)));
    return packet;
}

bool ProtocolAdapter::verifyChecksum(const QByteArray &packet)
{
    if (packet.size() < kMinPacketSize) {
        return false;
    }
    const uint8_t expected =
        static_cast<uint8_t>(packet.at(packet.size() - 1));
    return checksum(packet.left(packet.size() - 1)) == expected;
}

QByteArray ProtocolAdapter::usbSwitchBody(uint8_t requestType)
{
    uint8_t out[OP_CH9329_PKT_USB_SWITCH_SIZE] = {0};
    const int n = op_ch9329_build_usb_switch_packet(out, requestType);
    if (n <= 1) {
        return QByteArray();
    }
    return QByteArray(reinterpret_cast<const char *>(out), n - 1); // strip checksum
}

bool ProtocolAdapter::parseUsbSwitchResponse(const QByteArray &packet, bool *usbToTarget)
{
    if (usbToTarget != nullptr) {
        *usbToTarget = false;
    }
    uint8_t status = 0;
    const op_status_t rc = op_ch9329_parse_usb_switch_response(
        reinterpret_cast<const uint8_t *>(packet.constData()),
        static_cast<size_t>(packet.size()), &status);
    if (rc != OP_STATUS_OK) {
        return false;
    }
    if (status != OP_CH9329_USB_SWITCH_HOST && status != OP_CH9329_USB_SWITCH_TARGET) {
        return false;
    }
    if (usbToTarget != nullptr) {
        *usbToTarget = (status == OP_CH9329_USB_SWITCH_TARGET);
    }
    return true;
}

ParsedPacket ProtocolAdapter::parsePacket(const QByteArray &data)
{
    ParsedPacket result;
    result.rawPacket = data;

    if (data.size() < kMinPacketSize) {
        result.errorMessage = QStringLiteral("Packet too small");
        return result;
    }

    const auto *raw = reinterpret_cast<const uint8_t *>(data.constData());
    if (raw[0] != kHeader0 || raw[1] != kHeader1) {
        result.errorMessage = QStringLiteral("Invalid header");
        return result;
    }

    const int expectedSize = kMinPacketSize + static_cast<int>(raw[4]);
    if (data.size() < expectedSize) {
        result.errorMessage = QStringLiteral("Packet incomplete");
        return result;
    }

    // Core requires an exact-length slice.
    const QByteArray slice = data.left(expectedSize);
    op_ch9329_parsed_packet_t parsed;
    std::memset(&parsed, 0, sizeof(parsed));
    const op_status_t rc = op_ch9329_parse_packet(
        reinterpret_cast<const uint8_t *>(slice.constData()), expectedSize, &parsed);

    if (rc != OP_STATUS_OK && !parsed.valid) {
        // Header and length were already validated, so this is a checksum
        // mismatch: keep the legacy tolerance (still usable, flagged).
        result.errorMessage = QStringLiteral("Checksum verification failed");
    }

    result.commandCode = raw[3];
    result.responseCode = static_cast<uint8_t>(raw[3] | kResponseBit);
    result.payloadLength = raw[4];
    if (result.payloadLength > 0) {
        result.payload = slice.mid(5, result.payloadLength);
        if (!result.payload.isEmpty()) {
            result.status = static_cast<uint8_t>(result.payload.at(0));
        }
    }
    result.valid = true;
    result.rawPacket = slice;
    return result;
}

uint8_t ProtocolAdapter::getInfoCapabilities(const QByteArray &rawPacket)
{
    // 5-byte header + data[0..3]; capability bitmap is data[4] at index 9.
    // Legacy firmware / stock CH9329 return 0x00 (or omit the byte entirely).
    return rawPacket.size() >= 10 ? static_cast<uint8_t>(rawPacket[9]) : 0;
}
