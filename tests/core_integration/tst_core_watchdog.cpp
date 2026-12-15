#include <QtTest>

#include "serial/watchdog/CoreWatchdogBridge.h"

class TestCoreWatchdog : public QObject
{
    Q_OBJECT

private:
    struct Recorder {
        QList<op_connection_state_t> states;
        int recoveries = 0;
        bool probeResult = true;
        int probeCalls = 0;
    } rec;

    CoreWatchdogBridge::Config cfg()
    {
        CoreWatchdogBridge::Config c;
        c.degradeThreshold = 3;
        c.recoveryThreshold = 5;
        c.maxRecoveryAttempts = 2;
        c.healthIntervalMs = 100000; // periodic probe off during these tests
        c.baseDelayMs = 1000;
        c.maxDelayMs = 4000;
        c.multiplier = 2.0f;
        return c;
    }

    bool start(CoreWatchdogBridge &bridge, const CoreWatchdogBridge::Config &c)
    {
        return bridge.start(
            c,
            [this](op_connection_state_t, op_connection_state_t n, uint32_t) {
                rec.states.append(n);
            },
            [this](bool inRecovery) {
                rec.probeCalls++;
                if (inRecovery) {
                    rec.recoveries++;
                }
                return rec.probeResult;
            });
    }

private slots:
    void init() { rec = Recorder(); }

    void tst_degradeThenRecover()
    {
        CoreWatchdogBridge bridge;
        QVERIFY(start(bridge, cfg()));

        bridge.reportError();
        bridge.reportError();
        QCOMPARE(bridge.state(), OP_CONN_STATE_CONNECTED);

        bridge.reportError(); // 3rd -> degraded
        QCOMPARE(bridge.state(), OP_CONN_STATE_DEGRADED);

        bridge.reportError();
        bridge.reportError(); // 5th -> recovering
        QCOMPARE(bridge.state(), OP_CONN_STATE_RECOVERING);
        QVERIFY(rec.states.contains(OP_CONN_STATE_DEGRADED));
        QVERIFY(rec.states.contains(OP_CONN_STATE_RECOVERING));
    }

    void tst_reportSuccessResets()
    {
        CoreWatchdogBridge bridge;
        QVERIFY(start(bridge, cfg()));

        bridge.reportError();
        bridge.reportError();
        bridge.reportError();
        QCOMPARE(bridge.state(), OP_CONN_STATE_DEGRADED);

        bridge.reportSuccess();
        QCOMPARE(bridge.state(), OP_CONN_STATE_CONNECTED);
        QCOMPARE(bridge.consecutiveErrors(), 0u);
    }

    void tst_recoveryProbeSuccess()
    {
        CoreWatchdogBridge bridge;
        QVERIFY(start(bridge, cfg()));
        for (int i = 0; i < 5; ++i) {
            bridge.reportError();
        }
        QCOMPARE(bridge.state(), OP_CONN_STATE_RECOVERING);

        rec.probeResult = true;
        bridge.tick(1);                    // CLOSING -> WAITING
        bridge.tick(1000);                 // WAITING -> OPENING
        bridge.tick(1);                    // OPENING: probe -> CONNECTED

        QCOMPARE(bridge.state(), OP_CONN_STATE_CONNECTED);
        QCOMPARE(rec.recoveries, 1);
        QCOMPARE(bridge.consecutiveErrors(), 0u);
    }

    void tst_recoveryRetriesThenDisconnects()
    {
        CoreWatchdogBridge bridge;
        QVERIFY(start(bridge, cfg())); // maxRecoveryAttempts = 2
        for (int i = 0; i < 5; ++i) {
            bridge.reportError();
        }
        rec.probeResult = false;

        // Attempt 1
        bridge.tick(1);
        bridge.tick(1000);
        bridge.tick(1);
        QCOMPARE(bridge.state(), OP_CONN_STATE_RECOVERING);
        QCOMPARE(rec.recoveries, 1);
        QCOMPARE(bridge.currentBackoffMs(), 2000u); // base * multiplier

        // Attempt 2 (backoff now 2000ms) -> exhausted -> disconnected
        bridge.tick(1);
        bridge.tick(2000);
        bridge.tick(1);
        QCOMPARE(rec.recoveries, 2);
        QCOMPARE(bridge.state(), OP_CONN_STATE_DISCONNECTED);
        QVERIFY(rec.states.contains(OP_CONN_STATE_DISCONNECTED));
    }

    void tst_healthProbeFailureCountsAsError()
    {
        CoreWatchdogBridge::Config c = cfg();
        c.healthIntervalMs = 100;
        CoreWatchdogBridge bridge;
        QVERIFY(start(bridge, c));

        rec.probeResult = false;
        bridge.tick(100); // periodic probe fails -> error 1
        bridge.tick(100); // -> error 2
        bridge.tick(100); // -> error 3 => degraded
        QCOMPARE(bridge.state(), OP_CONN_STATE_DEGRADED);
        QCOMPARE(bridge.totalErrors(), 3u);
    }

    void tst_stopSafe()
    {
        CoreWatchdogBridge bridge;
        QVERIFY(start(bridge, cfg()));
        bridge.stop();
        QVERIFY(!bridge.isRunning());
        bridge.tick(1000);
        bridge.reportError(); // no crash
        bridge.stop();
    }
};

QTEST_MAIN(TestCoreWatchdog)
#include "tst_core_watchdog.moc"
