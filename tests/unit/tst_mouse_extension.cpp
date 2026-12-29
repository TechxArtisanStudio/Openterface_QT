#include <QtTest>

#include "target/InputAdapter.h"
#include "target/MouseManager.h"
#include "serial/ProtocolAdapter.h"
#include <openterface/protocol_ch9329.h>

class TestMouseExtension : public QObject
{
    Q_OBJECT

private:
    struct Frame {
        QByteArray body;
        bool waitForAck = false;
        uint8_t cmd() const { return static_cast<uint8_t>(body.at(3)); }
        uint8_t payloadLen() const { return static_cast<uint8_t>(body.at(4)); }
        uint8_t data0() const { return static_cast<uint8_t>(body.at(5)); }
        uint8_t buttons() const { return static_cast<uint8_t>(body.at(6)); }
        int8_t relWheel() const { return static_cast<int8_t>(body.at(9)); }
        int8_t absWheel() const { return static_cast<int8_t>(body.at(11)); }
    };

    static QVector<Frame> capture(MouseManager &mouse, const QVector<std::function<void(MouseManager &)>> &actions)
    {
        QVector<Frame> frames;
        mouse.setCommandSender([&frames](const QByteArray &body, bool waitForAck) {
            frames.append(Frame{body, waitForAck});
        });
        for (const auto &action : actions) {
            action(mouse);
        }
        return frames;
    }

    static QByteArray makeGetInfo(uint8_t capabilities)
    {
        QByteArray frame = QByteArray::fromHex("57AB0081080301000600000000"); // 13 bytes
        frame[9] = static_cast<char>(capabilities); // data[4]
        frame.append(static_cast<char>(ProtocolAdapter::checksum(frame)));    // checksum at [13]
        return frame;
    }

private slots:
    void tst_inputAdapter_extendedFrameLayout()
    {
        const QByteArray rel = InputAdapter::buildMouseRelExtBody(
            MouseManager::BTN_BACK | MouseManager::BTN_FORWARD, 10, -20, 1, -5);
        QCOMPARE(rel.size(), 10); // 5 header + 5 data (no checksum)
        QCOMPARE(static_cast<uint8_t>(rel[3]), 0x05);
        QCOMPARE(static_cast<uint8_t>(rel[4]), 0x05);
        QCOMPARE(static_cast<int8_t>(rel[5]), -5); // hpan
        QCOMPARE(static_cast<uint8_t>(rel[6]), 0x18); // bits 3 + 4
        QCOMPARE(static_cast<int8_t>(rel[7]), 10);
        QCOMPARE(static_cast<int8_t>(rel[8]), -20);
        QCOMPARE(static_cast<int8_t>(rel[9]), 1);

        const QByteArray abs = InputAdapter::buildMouseAbsExtBody(
            MouseManager::BTN_BACK, 2048, 1024, 2, 7);
        QCOMPARE(abs.size(), 12); // 5 header + 7 data (no checksum)
        QCOMPARE(static_cast<uint8_t>(abs[3]), 0x04);
        QCOMPARE(static_cast<uint8_t>(abs[4]), 0x07);
        QCOMPARE(static_cast<int8_t>(abs[5]), 7); // hpan
        QCOMPARE(static_cast<uint8_t>(abs[6]), 0x08);
        QCOMPARE(static_cast<uint16_t>(static_cast<uint8_t>(abs[7]) |
                                       (static_cast<uint16_t>(static_cast<uint8_t>(abs[8])) << 8)), 2048);
        QCOMPARE(static_cast<uint16_t>(static_cast<uint8_t>(abs[9]) |
                                       (static_cast<uint16_t>(static_cast<uint8_t>(abs[10])) << 8)), 1024);
        QCOMPARE(static_cast<int8_t>(abs[11]), 2);
    }

    void tst_protocolAdapter_getInfoCapabilities()
    {
        const QByteArray frame = makeGetInfo(OP_CH9329_CAP_MOUSE_EXT);
        QCOMPARE(frame.size(), 14);
        QVERIFY(ProtocolAdapter::verifyChecksum(frame));
        const ParsedPacket parsed = ProtocolAdapter::parsePacket(frame);
        QVERIFY(parsed.valid);
        QCOMPARE(parsed.commandCode, static_cast<uint8_t>(0x81));
        QCOMPARE(ProtocolAdapter::getInfoCapabilities(parsed.rawPacket), OP_CH9329_CAP_MOUSE_EXT);

        QCOMPARE(ProtocolAdapter::getInfoCapabilities(makeGetInfo(0x00)), 0);
        QCOMPARE(ProtocolAdapter::getInfoCapabilities(QByteArray::fromHex("57AB00810800000000")), 0);
    }

    void tst_mapQtButtonMask()
    {
        QCOMPARE(MouseManager::mapQtButtonMask(Qt::NoButton), 0);
        QCOMPARE(MouseManager::mapQtButtonMask(Qt::LeftButton), MouseManager::BTN_LEFT);
        QCOMPARE(MouseManager::mapQtButtonMask(Qt::RightButton), MouseManager::BTN_RIGHT);
        QCOMPARE(MouseManager::mapQtButtonMask(Qt::MiddleButton), MouseManager::BTN_MIDDLE);
        QCOMPARE(MouseManager::mapQtButtonMask(Qt::BackButton), MouseManager::BTN_BACK);
        QCOMPARE(MouseManager::mapQtButtonMask(Qt::ForwardButton), MouseManager::BTN_FORWARD);
        QCOMPARE(MouseManager::mapQtButtonMask(Qt::LeftButton | Qt::BackButton | Qt::ForwardButton),
                 static_cast<uint8_t>(MouseManager::BTN_LEFT | MouseManager::BTN_BACK |
                                      MouseManager::BTN_FORWARD));
    }

    void tst_mapScrollDelta()
    {
        QCOMPARE(MouseManager::mapScrollDelta(0), 0);
        QCOMPARE(MouseManager::mapScrollDelta(120), 2);
        QCOMPARE(MouseManager::mapScrollDelta(-120), -2);
        QCOMPARE(MouseManager::mapScrollDelta(49), 0);
        QCOMPARE(MouseManager::mapScrollDelta(100000), 127);
        QCOMPARE(MouseManager::mapScrollDelta(-100000), -127);
    }

    void tst_legacyFramesStripSideButtonsAndPan()
    {
        MouseManager mouse;
        QVERIFY(!mouse.mouseExtensionEnabled());
        const auto frames = capture(mouse, {
            [](MouseManager &m) { m.handleAbsoluteMouseAction(1000, 2000,
                MouseManager::BTN_LEFT | MouseManager::BTN_BACK | MouseManager::BTN_FORWARD, 0, 120); },
            [](MouseManager &m) { m.handleRelativeMouseAction(5, -3,
                MouseManager::BTN_BACK, 0, -120); }
        });
        QCOMPARE(frames.size(), 2);
        QCOMPARE(frames[0].cmd(), 0x04);
        QCOMPARE(frames[0].data0(), 0x02); // legacy absolute mode byte
        QCOMPARE(frames[0].buttons(), MouseManager::BTN_LEFT);
        QCOMPARE(frames[0].absWheel(), 0);
        QCOMPARE(frames[1].cmd(), 0x05);
        QCOMPARE(frames[1].data0(), 0x01); // legacy relative mode byte
        QCOMPARE(frames[1].buttons(), 0);
        QCOMPARE(mouse.getCurrentMouseButton(), 0);
    }

    void tst_extendedAbsoluteButtonStateAndPan()
    {
        MouseManager mouse;
        mouse.setMouseExtension(true);
        const auto frames = capture(mouse, {
            [](MouseManager &m) { m.handleAbsoluteMouseAction(2048, 4096,
                MouseManager::BTN_LEFT | MouseManager::BTN_BACK, 0, 0); },
            [](MouseManager &m) { m.handleAbsoluteMouseAction(2048, 4096,
                MouseManager::BTN_LEFT | MouseManager::BTN_BACK | MouseManager::BTN_FORWARD, 0, 0); },
            [](MouseManager &m) { m.handleAbsoluteMouseAction(2048, 4096,
                MouseManager::BTN_LEFT, 0, -100); },
            [](MouseManager &m) { m.handleAbsoluteMouseAction(2048, 4096,
                MouseManager::BTN_LEFT, -100, 0); },
        });
        QCOMPARE(frames.size(), 4);
        for (const Frame &f : frames) {
            QCOMPARE(f.cmd(), 0x04);
            QCOMPARE(f.payloadLen(), 0x07);
        }
        QCOMPARE(frames[0].data0(), 0); // idle hpan, not the legacy 0x02 mode byte
        QCOMPARE(frames[0].buttons(), MouseManager::BTN_LEFT | MouseManager::BTN_BACK);
        QCOMPARE(frames[0].absWheel(), 0);

        QCOMPARE(frames[1].buttons(), 0x19); // Left + Back + Forward
        QCOMPARE(frames[2].data0(), static_cast<uint8_t>(-2)); // -100 / 50
        QCOMPARE(frames[2].buttons(), MouseManager::BTN_LEFT);
        QCOMPARE(frames[3].data0(), 0);
        QCOMPARE(frames[3].absWheel(), static_cast<int8_t>(-2));
    }

    void tst_extendedRelativeButtonStateAndPan()
    {
        MouseManager mouse;
        mouse.setMouseExtension(true);
        const auto frames = capture(mouse, {
            [](MouseManager &m) { m.handleRelativeMouseAction(10, -20,
                MouseManager::BTN_FORWARD, 0, 100); }
        });
        QCOMPARE(frames.size(), 1);
        QCOMPARE(frames[0].cmd(), 0x05);
        QCOMPARE(frames[0].payloadLen(), 0x05);
        QCOMPARE(static_cast<int8_t>(frames[0].data0()), 2); // hpan
        QCOMPARE(frames[0].buttons(), MouseManager::BTN_FORWARD);
        QCOMPARE(static_cast<int8_t>(frames[0].body[7]), 10);
        QCOMPARE(static_cast<int8_t>(frames[0].body[8]), -20);
        QCOMPARE(frames[0].relWheel(), 0);
    }

    void tst_axisSplittingAndPacketCap()
    {
        MouseManager mouse;
        mouse.setMouseExtension(true);
        const auto frames = capture(mouse, {
            [](MouseManager &m) { m.handleAbsoluteMouseAction(100, 100,
                MouseManager::BTN_BACK, 0, 20000); } // 20000/50 = 400 hpan lines
        });
        QCOMPARE(frames.size(), 4); // 127 + 127 + 127 + 19
        int totalHpan = 0;
        for (const Frame &f : frames) {
            QCOMPARE(f.cmd(), 0x04);
            QCOMPARE(f.buttons(), MouseManager::BTN_BACK);
            totalHpan += static_cast<int8_t>(f.data0());
        }
        QCOMPARE(totalHpan, 400);
        QCOMPARE(static_cast<int8_t>(frames[0].data0()), 127);
        QCOMPARE(static_cast<int8_t>(frames[3].data0()), 19);

        mouse.reset();
        const auto capped = capture(mouse, {
            [](MouseManager &m) { m.handleRelativeMouseAction(2000, 0, 0, 0, 60000); }
        });
        QCOMPARE(capped.size(), MouseManager::MAX_PACKETS_PER_FLUSH);
        for (const Frame &f : capped) {
            QCOMPARE(static_cast<int8_t>(f.body[7]), 127);
            QCOMPARE(static_cast<int8_t>(f.data0()), 127);
            QCOMPARE(f.cmd(), 0x05);
        }
    }

    void tst_disableExtensionReleasesSideButtonsWithExtLayout()
    {
        MouseManager mouse;
        mouse.setMouseExtension(true);
        const auto frames = capture(mouse, {
            [](MouseManager &m) { m.handleAbsoluteMouseAction(500, 600,
                MouseManager::BTN_LEFT | MouseManager::BTN_BACK | MouseManager::BTN_FORWARD, 0, 0); },
            [](MouseManager &m) { m.setMouseExtension(false); }
        });
        QCOMPARE(frames.size(), 2);
        QCOMPARE(frames[1].cmd(), 0x04);
        QCOMPARE(frames[1].data0(), 0); // ext layout (hpan=0), NOT legacy mode byte 0x02
        QCOMPARE(frames[1].buttons(), MouseManager::BTN_LEFT); // side bits cleared
        QCOMPARE(mouse.getCurrentMouseButton(), MouseManager::BTN_LEFT);
        QVERIFY(!mouse.mouseExtensionEnabled());
    }

    void tst_releaseAllButtonsUsesExtLayoutAndClears()
    {
        MouseManager mouse;
        mouse.setMouseExtension(true);
        const auto frames = capture(mouse, {
            [](MouseManager &m) { m.handleAbsoluteMouseAction(800, 900,
                MouseManager::BTN_BACK, 0, 0); },
            [](MouseManager &m) { m.releaseAllButtons(); },
            [](MouseManager &m) { m.releaseAllButtons(); } // no-op when nothing held
        });
        QCOMPARE(frames.size(), 2);
        QCOMPARE(frames[1].cmd(), 0x04);
        QCOMPARE(frames[1].data0(), 0);
        QCOMPARE(frames[1].buttons(), 0);
        QCOMPARE(mouse.getCurrentMouseButton(), 0);
    }

    void tst_wheelAccumulationAndEnablingExtension()
    {
        MouseManager mouse;
        mouse.setMouseExtension(true);
        const auto frames = capture(mouse, {
            [](MouseManager &m) { m.handleAbsoluteMouseAction(10, 10, 0, 0, 40); },
            [](MouseManager &m) { m.handleAbsoluteMouseAction(10, 10, 0, 0, 40); } // 80/50 = 1 line, 30 left
        });
        QCOMPARE(frames.size(), 2);
        QCOMPARE(static_cast<int8_t>(frames[0].data0()), 0);
        QCOMPARE(static_cast<int8_t>(frames[1].data0()), 1);

        mouse.reset();
        const auto afterReset = capture(mouse, {
            [](MouseManager &m) { m.handleAbsoluteMouseAction(10, 10, 0, 0, 40); }
        });
        QCOMPARE(static_cast<int8_t>(afterReset[0].data0()), 0);
    }
};

QTEST_APPLESS_MAIN(TestMouseExtension)
#include "tst_mouse_extension.moc"
