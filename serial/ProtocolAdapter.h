#ifndef PROTOCOL_ADAPTER_H
#define PROTOCOL_ADAPTER_H

#include <QByteArray>

#include "protocol/SerialProtocol.h"

/**
 * CH9329 protocol helpers backed by Openterface_Core.
 *
 * Builders that feed SerialCommandCoordinator return packets WITHOUT the
 * trailing checksum (the coordinator appends it); buildPacket() is the
 * exception, matching the legacy "complete packet" contract.
 */
class ProtocolAdapter
{
public:
    /** Sum of all bytes in @p data (legacy calculateChecksum semantics). */
    static uint8_t checksum(const QByteArray &data);

    /** Append the checksum byte to a command body. */
    static QByteArray buildPacket(const QByteArray &commandData);

    /** Verify a complete packet (6+ bytes) against its trailing checksum. */
    static bool verifyChecksum(const QByteArray &packet);

    /** USB switch command body (10 bytes, no checksum). requestType: 0x00/0x01/0x03. */
    static QByteArray usbSwitchBody(uint8_t requestType);

    /** Parse a USB switch status response. Returns true on success. */
    static bool parseUsbSwitchResponse(const QByteArray &packet, bool *usbToTarget);

    /** Parse a raw packet with legacy tolerance for checksum mismatches. */
    static ParsedPacket parsePacket(const QByteArray &data);

    /** GET_INFO / 0x81 data[4] capability bitmap; 0 for short/legacy frames. */
    static uint8_t getInfoCapabilities(const QByteArray &rawPacket);
};

#endif // PROTOCOL_ADAPTER_H
