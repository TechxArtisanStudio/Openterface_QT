#include "CoreWatchdogBridge.h"

#include <cstring>

namespace {

op_status_t noopOpen(void *) { return OP_STATUS_OK; }
op_status_t noopClose(void *) { return OP_STATUS_OK; }

op_status_t noopRead(void *, uint8_t *, size_t, size_t *outLength)
{
    if (outLength != nullptr) {
        *outLength = 0;
    }
    return OP_STATUS_OK;
}

op_status_t noopWrite(void *, const uint8_t *, size_t) { return OP_STATUS_OK; }

op_status_t noopControl(void *, uint32_t, const uint8_t *, size_t,
                        uint8_t *, size_t, size_t *outLength)
{
    if (outLength != nullptr) {
        *outLength = 0;
    }
    return OP_STATUS_NOT_SUPPORTED;
}

const op_transport_vtable_t kNoopVtable = {
    &noopOpen, &noopClose, &noopRead, &noopWrite, &noopControl,
};

} // namespace

CoreWatchdogBridge::~CoreWatchdogBridge()
{
    stop();
}

bool CoreWatchdogBridge::start(const Config &config, StateFn onState, ProbeFn probe)
{
    stop();

    op_transport_init(&m_transport, OP_TRANSPORT_KIND_STUB, nullptr, &kNoopVtable);
    m_transport.is_open = 1;

    op_watchdog_config_t coreConfig;
    std::memset(&coreConfig, 0, sizeof(coreConfig));
    coreConfig.transport = &m_transport;
    coreConfig.degrade_threshold = config.degradeThreshold;
    coreConfig.recovery_threshold = config.recoveryThreshold;
    coreConfig.max_recovery_attempts = config.maxRecoveryAttempts;
    coreConfig.health_check_interval_ms = config.healthIntervalMs;
    coreConfig.backoff.base_interval_ms = config.baseDelayMs;
    coreConfig.backoff.max_interval_ms = config.maxDelayMs;
    coreConfig.backoff.multiplier = config.multiplier;
    coreConfig.state_cb = &CoreWatchdogBridge::stateTrampoline;
    coreConfig.state_cb_user_data = this;
    coreConfig.health_probe = &CoreWatchdogBridge::probeTrampoline;
    coreConfig.health_probe_context = this;

    if (op_watchdog_create(&coreConfig, &m_watchdog) != OP_STATUS_OK) {
        m_watchdog = nullptr;
        return false;
    }
    m_onState = std::move(onState);
    m_probe = std::move(probe);
    m_announcedState = op_watchdog_get_state(m_watchdog);
    return true;
}

void CoreWatchdogBridge::stop()
{
    if (m_watchdog != nullptr) {
        op_watchdog_destroy(m_watchdog);
        m_watchdog = nullptr;
    }
    m_onState = nullptr;
    m_probe = nullptr;
}

void CoreWatchdogBridge::tick(uint32_t elapsedMs)
{
    if (m_watchdog != nullptr) {
        op_watchdog_tick(m_watchdog, elapsedMs);
        syncState();
    }
}

void CoreWatchdogBridge::reportSuccess()
{
    if (m_watchdog != nullptr) {
        op_watchdog_report_ok(m_watchdog);
        syncState();
    }
}

void CoreWatchdogBridge::reportError()
{
    if (m_watchdog != nullptr) {
        op_watchdog_report_error(m_watchdog, OP_STATUS_IO_ERROR);
        syncState();
    }
}

void CoreWatchdogBridge::syncState()
{
    if (m_watchdog == nullptr || !m_onState) {
        return;
    }
    const op_connection_state_t current = op_watchdog_get_state(m_watchdog);
    if (current == m_announcedState) {
        return;
    }
    const op_connection_state_t previous = m_announcedState;
    m_announcedState = current;
    m_onState(previous, current, op_watchdog_consecutive_errors(m_watchdog));
}

op_connection_state_t CoreWatchdogBridge::state() const
{
    return m_watchdog != nullptr ? op_watchdog_get_state(m_watchdog)
                                 : OP_CONN_STATE_CONNECTED;
}

uint32_t CoreWatchdogBridge::consecutiveErrors() const
{
    return m_watchdog != nullptr ? op_watchdog_consecutive_errors(m_watchdog) : 0;
}

uint32_t CoreWatchdogBridge::totalErrors() const
{
    return m_watchdog != nullptr ? op_watchdog_total_errors(m_watchdog) : 0;
}

uint32_t CoreWatchdogBridge::recoveryAttempts() const
{
    return m_watchdog != nullptr ? op_watchdog_recovery_attempts(m_watchdog) : 0;
}

uint32_t CoreWatchdogBridge::currentBackoffMs() const
{
    return m_watchdog != nullptr ? op_watchdog_current_backoff_interval(m_watchdog) : 0;
}

op_status_t CoreWatchdogBridge::probeTrampoline(void *context)
{
    auto *self = static_cast<CoreWatchdogBridge *>(context);
    if (self == nullptr || !self->m_probe) {
        return OP_STATUS_OK;
    }
    const bool inRecovery = op_watchdog_get_state(self->m_watchdog) == OP_CONN_STATE_RECOVERING;
    return self->m_probe(inRecovery) ? OP_STATUS_OK : OP_STATUS_IO_ERROR;
}

void CoreWatchdogBridge::stateTrampoline(const op_connection_event_t *event)
{
    if (event == nullptr || event->user_data == nullptr) {
        return;
    }
    auto *self = static_cast<CoreWatchdogBridge *>(event->user_data);
    self->m_announcedState = event->new_state;
    if (self->m_onState) {
        self->m_onState(event->old_state, event->new_state, event->consecutive_errors);
    }
}
