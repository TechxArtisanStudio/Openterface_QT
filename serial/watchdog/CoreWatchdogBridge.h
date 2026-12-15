#ifndef CORE_WATCHDOG_BRIDGE_H
#define CORE_WATCHDOG_BRIDGE_H

#include <cstdint>
#include <functional>
#include <memory>

#include <openterface/transport.h>
#include <openterface/watchdog.h>

/**
 * Thin, tick-driven bridge over Openterface_Core's connection watchdog.
 *
 * Core is given a no-op transport so it never touches the real serial port:
 * recovery is performed by the application (the health probe is called again
 * at each recovery attempt, and the caller executes the real reopen there).
 * All timing is driven by tick(), so no threads are created here.
 */
class CoreWatchdogBridge
{
public:
    struct Config {
        uint32_t degradeThreshold = 3;
        uint32_t recoveryThreshold = 5;
        uint32_t maxRecoveryAttempts = 5;
        uint32_t healthIntervalMs = 30000;
        uint32_t baseDelayMs = 1000;
        uint32_t maxDelayMs = 10000;
        float multiplier = 2.0f;
    };

    using StateFn = std::function<void(op_connection_state_t oldState,
                                       op_connection_state_t newState,
                                       uint32_t consecutiveErrors)>;
    /** inRecovery=true when Core is probing inside a recovery cycle. */
    using ProbeFn = std::function<bool(bool inRecovery)>;

    CoreWatchdogBridge() = default;
    ~CoreWatchdogBridge();

    CoreWatchdogBridge(const CoreWatchdogBridge &) = delete;
    CoreWatchdogBridge &operator=(const CoreWatchdogBridge &) = delete;

    bool start(const Config &config, StateFn onState, ProbeFn probe);
    void stop();
    bool isRunning() const { return m_watchdog != nullptr; }

    void tick(uint32_t elapsedMs);
    void reportSuccess();
    void reportError();

    op_connection_state_t state() const;
    uint32_t consecutiveErrors() const;
    uint32_t totalErrors() const;
    uint32_t recoveryAttempts() const;
    uint32_t currentBackoffMs() const;

private:
    static op_status_t probeTrampoline(void *context);
    static void stateTrampoline(const op_connection_event_t *event);

    /* Core assigns some recovery states directly without firing state_cb
     * (e.g. recovered-attempts-exhausted -> DISCONNECTED); re-sync after every
     * operation so observers never miss a transition. */
    void syncState();

    op_transport_t m_transport{};
    op_watchdog_t *m_watchdog = nullptr;
    StateFn m_onState;
    ProbeFn m_probe;
    op_connection_state_t m_announcedState = OP_CONN_STATE_CONNECTED;
};

#endif // CORE_WATCHDOG_BRIDGE_H
