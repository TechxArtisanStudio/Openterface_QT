#include <QtTest>

#include "serial/ProtocolAdapter.h"

class TestProtocolAdapter : public QObject
{
    Q_OBJECT

private:
    static QByteArray hex(const char *s) { return QByteArray::fromHex(QByteArray(s)); }

private slots:
    // ── Checksum / packet build ───────────────────────────────────────────

    void tst_checksum_keyboardBody()
    {
        const QByteArray body = hex("57AB0002080100060000000000");
        QCOMPARE(ProtocolAdapter::checksum(body), quint8(0x13));
    }

    void tst_checksum_empty()
    {
        QCOMPARE(ProtocolAdapter::checksum(QByteArray()), quint8(0x00));
    }

    void tst_checksum_matchesLegacySum()
    {
        // Step 1 guard: Core checksum must equal the legacy "sum all bytes & 0xFF".
        const QList<QByteArray> vectors = {
            hex("57AB0002080100060000000000"),
            hex("57AB0017050000000000"),
            hex("57AB000107"),
            hex("57AB000400070200"),
        };
        for (const QByteArray &v : vectors) {
            quint32 sum = 0;
            for (char b : v) {
                sum += static_cast<quint8>(b);
            }
            QCOMPARE(ProtocolAdapter::checksum(v), quint8(sum % 256));
        }
    }

    void tst_buildPacket_appendsChecksum()
    {
        const QByteArray body = hex("57AB0002080100060000000000");
        const QByteArray packet = ProtocolAdapter::buildPacket(body);
        QCOMPARE(packet, hex("57AB000208010006000000000013"));
        QCOMPARE(packet.size(), 14);
    }

    void tst_verifyChecksum_valid()
    {
        QVERIFY(ProtocolAdapter::verifyChecksum(
            hex("57AB000208010006000000000013")));
    }

    void tst_verifyChecksum_bad()
    {
        QVERIFY(!ProtocolAdapter::verifyChecksum(
            hex("57AB000208010006000000000014")));
    }

    void tst_verifyChecksum_tooShort()
    {
        QVERIFY(!ProtocolAdapter::verifyChecksum(hex("57AB00")));
    }

    // ── USB switch ────────────────────────────────────────────────────────

    void tst_usbSwitchBody_host()
    {
        QCOMPARE(ProtocolAdapter::usbSwitchBody(0x00), hex("57AB0017050000000000"));
    }

    void tst_usbSwitchBody_target()
    {
        QCOMPARE(ProtocolAdapter::usbSwitchBody(0x01), hex("57AB0017050000000001"));
    }

    void tst_usbSwitchBody_query()
    {
        QCOMPARE(ProtocolAdapter::usbSwitchBody(0x03), hex("57AB0017050000000003"));
    }

    void tst_parseUsbSwitchResponse_host()
    {
        bool toTarget = true;
        QVERIFY(ProtocolAdapter::parseUsbSwitchResponse(hex("57AB009701009A"), &toTarget));
        QCOMPARE(toTarget, false);
    }

    void tst_parseUsbSwitchResponse_target()
    {
        bool toTarget = false;
        QVERIFY(ProtocolAdapter::parseUsbSwitchResponse(hex("57AB009701019B"), &toTarget));
        QCOMPARE(toTarget, true);
    }

    void tst_parseUsbSwitchResponse_badChecksum()
    {
        bool toTarget = false;
        QVERIFY(!ProtocolAdapter::parseUsbSwitchResponse(hex("57AB0097010100"), &toTarget));
    }

    void tst_parseUsbSwitchResponse_tooShort()
    {
        bool toTarget = false;
        QVERIFY(!ProtocolAdapter::parseUsbSwitchResponse(hex("57AB00970101"), &toTarget));
    }

    // ── Packet parse ──────────────────────────────────────────────────────

    void tst_parseKeyboardResponse()
    {
        const auto parsed = ProtocolAdapter::parsePacket(
            hex("57AB008208020000040000000092"));
        QVERIFY(parsed.valid);
        QVERIFY(parsed.errorMessage.isEmpty());
        QCOMPARE(parsed.commandCode, quint8(0x82));
        QCOMPARE(parsed.payloadLength, quint8(0x08));
        QCOMPARE(parsed.status, quint8(0x02));
        QCOMPARE(parsed.payload, hex("0200000400000000"));
    }

    void tst_parseMouseRelResponse()
    {
        const auto parsed = ProtocolAdapter::parsePacket(
            hex("57AB0085050100 0AFB01 93"));
        QVERIFY(parsed.valid);
        QCOMPARE(parsed.commandCode, quint8(0x85));
        QCOMPARE(parsed.payloadLength, quint8(0x05));
        QCOMPARE(parsed.status, quint8(0x01));
        QCOMPARE(parsed.payload, hex("01000AFB01"));
    }

    void tst_parseTrailingBytesIgnored()
    {
        // Legacy parser tolerated extra trailing bytes beyond the packet.
        const auto parsed = ProtocolAdapter::parsePacket(
            hex("57AB008208020000040000000092FFEE"));
        QVERIFY(parsed.valid);
        QCOMPARE(parsed.rawPacket.size(), 14);
    }

    void tst_parseBadChecksumStillValid()
    {
        // Legacy tolerance: checksum mismatch is flagged but packet is usable.
        const auto parsed = ProtocolAdapter::parsePacket(
            hex("57AB008208020000040000000000"));
        QVERIFY(parsed.valid);
        QCOMPARE(parsed.errorMessage, QStringLiteral("Checksum verification failed"));
        QCOMPARE(parsed.status, quint8(0x02));
    }

    void tst_parseTooShort()
    {
        const auto parsed = ProtocolAdapter::parsePacket(hex("57AB00082"));
        QVERIFY(!parsed.valid);
        QVERIFY(!parsed.errorMessage.isEmpty());
    }

    void tst_parseBadHeader()
    {
        const auto parsed = ProtocolAdapter::parsePacket(
            hex("00AA008208020000040000000092"));
        QVERIFY(!parsed.valid);
    }

    void tst_parseIncomplete()
    {
        // Length field promises 8 payload bytes but only 4 are present.
        const auto parsed = ProtocolAdapter::parsePacket(hex("57AB008208020000 04"));
        QVERIFY(!parsed.valid);
    }
};

QTEST_MAIN(TestProtocolAdapter)
#include "tst_protocol_adapter.moc"
