#include <QtTest>

#include <QSerialPort>
#include <QSerialPortInfo>

#include <openterface/protocol_ch9329.h>

#include "serial/ProtocolAdapter.h"

// Live hardware check for the "target USB connected" status path.
//
// This is not part of the default ctest run (it needs a real device and an
// exclusive port). Run it manually with the app closed:
//
//   set OPF_EXPECT_TARGET=0   (optional: assert the physical state you set up)
//   set OPF_TEST_BAUD=115200  (optional; default tries 115200 then 9600)
//   build\tst_target_status_live.exe
//
// It prints:
//   TARGET_CONNECTED=0|1   (GET_INFO 0x81, payload[1])
//   USB_SWITCH=HOST|TARGET (0x17/0x03 query -> 0x97 response)
class TestTargetStatusLive : public QObject
{
    Q_OBJECT

private:
    QString m_portName;
    int m_baud = 0;

    static QByteArray makePacket(const QByteArray &body)
    {
        return ProtocolAdapter::buildPacket(body);
    }

    // Read one full CH9329 packet (header + len + checksum) with a deadline.
    static QByteArray readPacket(QSerialPort &port, int timeoutMs)
    {
        QByteArray acc;
        QElapsedTimer timer;
        timer.start();

        while (timer.elapsed() < timeoutMs) {
            if (!port.waitForReadyRead(50)) {
                continue;
            }
            acc.append(port.readAll());

            if (acc.size() >= 5
                && (static_cast<uint8_t>(acc.at(0)) != 0x57
                    || static_cast<uint8_t>(acc.at(1)) != 0xAB)) {
                acc.clear(); // resync on garbage
                continue;
            }
            if (acc.size() >= 5) {
                const int expected = 6 + static_cast<uint8_t>(acc.at(4));
                if (acc.size() >= expected) {
                    return acc.left(expected);
                }
            }
        }
        return acc;
    }

    bool sendAndExpect(QSerialPort &port, const QByteArray &body,
                       uint8_t expectedCmd, QByteArray *outPacket)
    {
        const QByteArray packet = makePacket(body);
        port.clear();
        if (port.write(packet) != packet.size() || !port.waitForBytesWritten(500)) {
            qWarning().noquote() << "TX failed:" << packet.toHex(' ');
            return false;
        }
        qInfo().noquote() << "TX:" << packet.toHex(' ');

        const QByteArray response = readPacket(port, 800);
        if (response.isEmpty()) {
            qWarning() << "RX: <timeout>";
            return false;
        }
        qInfo().noquote() << "RX:" << response.toHex(' ');

        if (response.size() < 6 || static_cast<uint8_t>(response.at(3)) != expectedCmd) {
            qWarning() << "Unexpected response command, wanted 0x"
                       << QString::number(expectedCmd, 16);
            return false;
        }
        if (outPacket != nullptr) {
            *outPacket = response;
        }
        return true;
    }

    bool openPort(QSerialPort &port, int baud)
    {
        port.setPortName(m_portName);
        port.setBaudRate(baud);
        if (!port.open(QIODevice::ReadWrite)) {
            qWarning() << "Cannot open" << m_portName << ":" << port.errorString();
            return false;
        }
        port.clear();
        return true;
    }

    void resolvePort()
    {
        m_portName = qEnvironmentVariable("OPF_TEST_PORT");
        if (!m_portName.isEmpty()) {
            return;
        }
        for (const QSerialPortInfo &info : QSerialPortInfo::availablePorts()) {
            const bool ch9329 = info.vendorIdentifier() == 0x1A86
                                && info.productIdentifier() == 0x7523;
            const bool ch32v208 = info.vendorIdentifier() == 0x1A86
                                  && info.productIdentifier() == 0xFE0C;
            if (ch9329 || ch32v208) {
                m_portName = info.portName();
                return;
            }
        }
    }

private slots:
    void initTestCase()
    {
        resolvePort();
        if (m_portName.isEmpty()) {
            QSKIP("No Openterface serial port found (set OPF_TEST_PORT=COMx).");
        }
        m_baud = qEnvironmentVariableIntValue("OPF_TEST_BAUD");
        qInfo() << "Using port" << m_portName;
    }

    void tst_target_status_readable()
    {
        QSerialPort port;
        int baud = m_baud > 0 ? m_baud : 115200;
        if (!openPort(port, baud)) {
            QFAIL("Port is busy - close the Openterface app first (exclusive access).");
        }

        QByteArray response;
        bool ok = sendAndExpect(port, QByteArray::fromHex("57AB000100"),
                                /*GET_INFO response*/ 0x81, &response);
        if (!ok && m_baud == 0) {
            qInfo() << "No response at 115200, trying 9600";
            port.setBaudRate(9600);
            port.clear();
            ok = sendAndExpect(port, QByteArray::fromHex("57AB000100"), 0x81, &response);
        }
        QVERIFY2(ok, "No GET_INFO response - serial link or baud is wrong");

        QVERIFY2(response.size() >= 8, "GET_INFO response too short");
        const bool targetConnected = static_cast<uint8_t>(response.at(6)) == 0x01;
        qInfo().noquote() << "TARGET_CONNECTED=" << (targetConnected ? 1 : 0);

        const QString expected = qEnvironmentVariable("OPF_EXPECT_TARGET");
        if (!expected.isEmpty()) {
            qInfo() << "Expected TARGET_CONNECTED=" << expected << "(physical state)";
            QCOMPARE(targetConnected, expected == "1");
        }

        port.close();
    }

    void tst_usb_switch_status_readable()
    {
        QSerialPort port;
        const int baud = m_baud > 0 ? m_baud : 115200;
        if (!openPort(port, baud)) {
            QFAIL("Port is busy - close the Openterface app first (exclusive access).");
        }

        QByteArray response;
        // 0x17 / request 0x03 = USB switch status query (body without checksum).
        const bool ok = sendAndExpect(port, ProtocolAdapter::usbSwitchBody(0x03),
                                      /*USB switch response*/ 0x97, &response);
        if (!ok) {
            // CH9329 (Mini-KVM) does not answer this query; the app only polls
            // it for CH32V208 (KVM-Go).
            QSKIP("No 0x97 response - expected on CH9329; only CH32V208 answers 0x17/0x03");
        }

        bool toTarget = false;
        if (ProtocolAdapter::parseUsbSwitchResponse(response, &toTarget)) {
            qInfo().noquote() << "USB_SWITCH=" << (toTarget ? "TARGET" : "HOST");
        } else {
            qWarning() << "USB switch response present but failed to parse:" << response.toHex(' ');
        }

        port.close();
    }
};

QTEST_GUILESS_MAIN(TestTargetStatusLive)
#include "tst_target_status_live.moc"
