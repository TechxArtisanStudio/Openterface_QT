#include <QtTest>

#include "scripts/KeyboardMousePackets.h"
#include "serial/ProtocolAdapter.h"

// Step 4 regression: script packet bodies must NOT carry a checksum (the
// coordinator appends exactly one on send). The legacy script path appended a
// checksum itself, producing a double-checksum frame on the wire.
class TestScriptPackets : public QObject
{
    Q_OBJECT

private:
    static QByteArray hex(const char *s) { return QByteArray::fromHex(QByteArray(s)); }

private slots:
    void tst_keyboardBody()
    {
        const QByteArray report8 = hex("0100060000000000");
        const QByteArray body = km_packets::keyboardBody(report8);
        QCOMPARE(body, hex("57AB0002080100060000000000"));
        QCOMPARE(body.size(), 13);
    }

    void tst_keyboardBody_shortInput()
    {
        QVERIFY(km_packets::keyboardBody(hex("0100")).isEmpty());
    }

    void tst_mouseAbsBody()
    {
        const uint8_t xle[2] = {0x00, 0x08}; // 2048
        const uint8_t yle[2] = {0x00, 0x04}; // 1024
        const QByteArray body = km_packets::mouseAbsBody(0x01, xle, yle, 0xFF);
        QCOMPARE(body, hex("57AB000407020100080004FF"));
        QCOMPARE(body.size(), 12);
    }

    void tst_mouseAbsBody_release()
    {
        const uint8_t xle[2] = {0x00, 0x08};
        const uint8_t yle[2] = {0x00, 0x04};
        const QByteArray body = km_packets::mouseAbsBody(0x00, xle, yle, 0xFF);
        QCOMPARE(body, hex("57AB000407020000080004FF"));
    }

    void tst_mouseRelBody()
    {
        const QByteArray body = km_packets::mouseRelBody(0x00, 0x0A, 0xFB, 0x01);
        QCOMPARE(body, hex("57AB00050501000AFB01"));
        QCOMPARE(body.size(), 10);
    }

    void tst_bodiesTakeExactlyOneChecksum()
    {
        // What the coordinator does: body + one checksum byte = valid packet.
        const QByteArray body = km_packets::mouseRelBody(0x01, 5, 5, 0);
        const QByteArray packet = ProtocolAdapter::buildPacket(body);
        QCOMPARE(packet.size(), body.size() + 1);
        QVERIFY(ProtocolAdapter::verifyChecksum(packet));
    }
};

QTEST_MAIN(TestScriptPackets)
#include "tst_script_packets.moc"
