/* Exercise the real driver with the existing UART fake, including delayed
 * responses. These are operational regression tests, never physical safety tests. */
#define main existing_driver_suite
#include "test_v20.c"
#undef main
#include "V20Simulation.h"
#include "StateMachine.h"

static void test_safe_stop_after_fault(void)
{
    boot();
    MotorRequest r = request(true, 50);
    assert(V20Modbus_Arm());
    run_until_command(&r);
    fake.fail_read = true;
    /* Persistent loss latches once the comm-loss window has expired. */
    pump(&r, (V20_COMM_LOSS_TIMEOUT_MS + V20_COMMAND_PERIOD_MS) * 1000u / CONTROL_PERIOD_US);
    assert(status().run_locked && !V20Modbus_Arm());
    fake.fail_read = false;
    pump(&r, 80);
    assert(fake.stw == 0x047e && status().communication_ok && status().run_locked);
    unsigned runs = fake.run_commands;
    r.epoch++;
    pump(&r, 80);
    assert(fake.run_commands == runs && !V20Modbus_Arm());

    /* Transport never recovers: STOP retries remain finite. */
    boot();
    assert(V20Modbus_Arm());
    r = request(true, 50);
    run_until_command(&r);
    fake.fail_write = true;
    pump(&r, 300);
    assert(status().run_locked && status().stop_attempts == V20_STOP_MAX_ATTEMPTS);
    unsigned attempts = status().stop_attempts;
    pump(&r, 300);
    assert(status().stop_attempts == attempts);
}

static void test_enabled_feedback_and_delayed_reply(void)
{
    /* STOP observed while a RUN echo is outstanding cannot authorize a new RUN. */
    boot();
    MotorRequest inflight = request(true, 50);
    assert(V20Modbus_Arm());
    while (fake.run_commands == 0)
        step(&inflight, true, true);
    unsigned runs_sent = fake.run_commands;
    V20Modbus_Disarm();
    inflight.run = false;
    pump(&inflight, 60);
    assert(fake.run_commands == runs_sent && fake.stw == 0x047e && !status().run_authorized);

    boot();
    MotorRequest r = request(true, 0);
    assert(V20Modbus_Arm());
    int64_t start_us = now_us;
    assert(!V20Modbus_StartConfirmed(start_us));
    run_until_command(&r);
    assert(!V20Modbus_StartConfirmed(start_us));
    fake.status = 0x0237;
    pump(&r, 30);
    assert(V20Modbus_StartConfirmed(start_us));
    fake.status = 0x0233; /* Unexpected drive reboot/loss of enabled state. */
    pump(&r, 30);
    assert(status().run_locked && !V20Modbus_Arm() && fake.stw == 0x047e);

    boot();
    r = request(false, 0);
    /* Leave a response in the UART until after its timeout by fragmenting zero
     * available bytes; inject it during quarantine, never as a new response. */
    unsigned reads = fake.reads;
    while (fake.reads == reads)
        step(&r, true, true);
    fake.rx_size = fake.rx_offset = 0; /* Lose this specific read reply. */
    pump(&r, 8);
    assert(!status().run_locked); /* First read timeout is recoverable. */
    unsigned errors = status().errors;
    uint8_t late[] = {1, 3, 4, 0x02, 0x37, 0, 0, 0, 0};
    uint16_t crc = V20Modbus_Crc16(late, 7);
    late[7] = (uint8_t)crc;
    late[8] = (uint8_t)(crc >> 8);
    memcpy(fake.rx, late, sizeof(late));
    fake.rx_size = sizeof(late);
    fake.rx_offset = 0;
    step(&r, true, true);
    assert(fake.rx_offset == fake.rx_size);
    assert(!status().operation_enabled); /* Drained, not decoded. */
    pump(&r, 80);
    assert(status().errors >= errors && !status().run_locked);
    assert(status().recovered_transactions == 1 && status().retries == 1);

    /* Stop confirmation needs a read REQUEST after the acknowledged OFF1. */
    V20Modbus_RequestRecheck();
    pump(&r, 40);
    int64_t stop_us = now_us;
    V20Modbus_Disarm();
    run_until_command(&r);
    assert(!V20Modbus_StopConfirmed(stop_us, .1f));
    for (unsigned i = 0; i < 40 && !V20Modbus_StopConfirmed(stop_us, .1f); ++i)
        step(&r, true, true);
    assert(V20Modbus_StopConfirmed(stop_us, .1f));
    /* MCU reboot destroys previous arm/ack history; stale RUN intent is inert. */
    assert(V20Modbus_Init());
    r = request(true, 50);
    unsigned before = fake.run_commands;
    pump(&r, 60);
    assert(!status().run_authorized && fake.run_commands == before);
}

static void test_fault_ack_gate(void)
{
    boot();
    fake.status = 0x0239;
    MotorRequest r = request(false, 0);
    pump(&r, 30);
    V20Modbus_RequestRecheck();
    bool accepted = V20Modbus_RequestFaultAck();
    assert(accepted == (V20_FAULT_ACK_VERIFIED != 0));
    unsigned runs = fake.run_commands;
    pump(&r, 80);
    assert(fake.run_commands == runs && (fake.stw & 1u) == 0);
    assert(status().drive_fault_free == (V20_FAULT_ACK_VERIFIED != 0));
    assert(!status().fault_ack_pending);
    if (V20_FAULT_ACK_VERIFIED)
    {
        fake.status = 0x0239;
        pump(&r, 30);
        assert(V20Modbus_RequestFaultAck());
        step(&r, true, false); /* Safety loss cancels queued acknowledgment. */
        pump(&r, 50);
        assert(!status().drive_fault_free && !status().fault_ack_pending);
    }
}

static MachineInputs inputs(void)
{
    return (MachineInputs){.now_ms = 1000,
                           .safety = {.valid = true,
                                      .commissioned = true,
                                      .relay_ok = true,
                                      .stop_ok = true,
                                      .outputs_ok = true,
                                      .tick_ms = 1000},
                           .sensor_ok = true,
                           .pi_ok = true,
                           .drive_ready = true,
                           .drive_ok = true,
                           .drive_fault_free = true,
                           .drive_communication_ok = true,
                           .v20_response_received = true,
                           .v20_modbus_initialized = true,
                           .v20_diagnostics_complete = true,
                           .v20_configuration_valid = true,
                           .v20_run_commissioned = true,
                           .stop_command_acknowledged = true};
}

static void test_startup_reset_gate(void)
{
    StateMachine m;
    MachineInputs i = inputs();
    i.manual_mode = false; /* AUTO Pitot missing: startup must still finish. */
    i.sensor_ok = false;
    StateMachine_Init(&m, i.now_ms);
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_FAULT && m.fault == FAULT_STARTUP_RESET_REQUIRED);
    assert(!m.reset_accepted && !m.permissive);

    for (unsigned n = 0; n < 8; ++n)
    {
        i.now_ms += 10;
        i.safety.tick_ms = i.now_ms;
        StateMachine_Step(&m, &i);
        assert(m.state == STATE_FAULT);
    }

    i.reset = true;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_WAIT && m.reset_accepted);
    /* Pitot is still absent in AUTO: no transition toward motor operation. */
    i.reset = false;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_WAIT);
    assert(!m.permissive);

    /* E-stop must override startup reset required; release alone cannot clear. */
    StateMachine_Init(&m, i.now_ms);
    i.safety.estop_pressed = true;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_FAULT && m.fault == FAULT_EMERGENCY_STOP);
    i.safety.estop_pressed = false;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_FAULT);
    i.reset = true;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_WAIT && m.reset_accepted);
}

static void test_state_phases(void)
{
    StateMachine m = {.state = STATE_WAIT};
    MachineInputs i = inputs();
    i.reset = true;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_WAIT && m.reset_pending);
    i.reset = false;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_STOPPED_PREPARE && m.permissive);
    assert(!i.start_confirmed);
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_STOPPED_PREPARE);
    i.stopped_prepared = true;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_READY && m.permissive);
    i.start = true;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_STARTING);
    i.start = false;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_STARTING);
    i.start_confirmed = true;
    i.drive_operation_enabled = true;
    StateMachine_Step(&m, &i);
    /* RUN acknowledged at 0 Hz: STARTING ramps to the startup frequency. */
    assert(m.state == STATE_STARTING);
    FrequencyLimits limits = StateMachine_FrequencyLimits(m.state, i.start_confirmed);
    assert(limits.min_hz == FREQUENCY_STARTUP_HZ && limits.max_hz == FREQUENCY_STARTUP_HZ);
    i.running_frequency_reached = true;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_RUNNING);
    limits = StateMachine_FrequencyLimits(m.state, true);
    assert(limits.min_hz == FREQUENCY_MIN_RUNNING_HZ && limits.max_hz == FREQUENCY_MAX_RUNNING_HZ);
    assert(StateMachine_LimitFrequency(&limits, 5) == FREQUENCY_MIN_RUNNING_HZ);
    assert(StateMachine_LimitFrequency(&limits, 30) == 30);
    assert(StateMachine_LimitFrequency(&limits, 55) == FREQUENCY_MAX_RUNNING_HZ);
    assert(StateMachine_LimitFrequency(&limits, NAN) == FREQUENCY_MIN_RUNNING_HZ);
    i.drive_operation_enabled = false;
    StateMachine_Step(&m, &i);
    assert(m.fault == FAULT_DRIVE_INHIBIT);
    i = inputs();
    m = (StateMachine){.state = STATE_READY};
    i.start = true;
    StateMachine_Step(&m, &i);
    i.start = false;
    i.now_ms += V20_START_TIMEOUT_MS;
    i.safety.tick_ms = i.now_ms;
    StateMachine_Step(&m, &i);
    assert(m.fault == FAULT_START_TIMEOUT);
    /* RUN acknowledged but the V20 never reaches the running minimum (ramp
     * too slow, stall, stale feedback): the existing start-timeout fault. */
    i = inputs();
    m = (StateMachine){.state = STATE_READY};
    i.start = true;
    StateMachine_Step(&m, &i);
    i.start = false;
    i.start_confirmed = i.drive_operation_enabled = true;
    i.now_ms += STARTUP_FREQUENCY_TIMEOUT_MS - 1;
    i.safety.tick_ms = i.now_ms;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_STARTING && m.fault == FAULT_NONE);
    i.now_ms += 1;
    i.safety.tick_ms = i.now_ms;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_FAULT && m.fault == FAULT_START_TIMEOUT && !m.permissive);
    /* Every state other than RUNNING and confirmed STARTING commands 0 Hz. */
    for (MachineState s = STATE_INIT; s <= STATE_STARTING; s++)
    {
        const FrequencyLimits l = StateMachine_FrequencyLimits(s, true);
        if (s == STATE_RUNNING || s == STATE_STARTING)
            continue;
        assert(l.min_hz == FREQUENCY_STOP_HZ && l.max_hz == FREQUENCY_STOP_HZ);
    }
    limits = StateMachine_FrequencyLimits(STATE_STARTING, false);
    assert(limits.max_hz == FREQUENCY_STOP_HZ); /* zero reference until RUN acknowledged */
    /* E-stop during STARTING (both phases): immediate FAULT, no RUNNING. */
    for (int phase = 0; phase < 2; phase++)
    {
        i = inputs();
        m = (StateMachine){.state = STATE_STARTING, .entered_ms = i.now_ms};
        i.start_confirmed = phase == 1;
        i.safety.estop_pressed = true;
        StateMachine_Step(&m, &i);
        assert(m.state == STATE_FAULT && m.fault == FAULT_EMERGENCY_STOP);
    }
    /* E-stop during RUNNING. */
    i = inputs();
    m = (StateMachine){.state = STATE_RUNNING, .entered_ms = i.now_ms};
    i.start_confirmed = i.drive_operation_enabled = i.running_frequency_reached = true;
    i.safety.estop_pressed = true;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_FAULT && m.fault == FAULT_EMERGENCY_STOP);
    i = inputs();
    m = (StateMachine){.state = STATE_STARTING};
    i.stop = true;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_STOP);
    i = inputs();
    m = (StateMachine){.state = STATE_READY};
    i.v20_configuration_valid = false;
    StateMachine_Step(&m, &i);
    assert(m.fault == FAULT_CONFIGURATION);
    i = inputs();
    m = (StateMachine){.state = STATE_READY};
    i.drive_fault = true;
    StateMachine_Step(&m, &i);
    assert(m.fault == FAULT_VFD);
    i = inputs();
    m = (StateMachine){.state = STATE_READY};
    i.drive_communication_ok = false;
    StateMachine_Step(&m, &i);
    assert(m.fault == FAULT_MODBUS);
}

static void test_model(void)
{
    V20Simulation v;
    V20Simulation_Init(&v);
    v.relay_required = true;
    v.relay_permission = false;
    V20Simulation_Step(&v, .01f);
    assert((V20Simulation_Status(&v) & 0x50u) == 0x40u);
    v.relay_permission = true;
    V20Simulation_Command(&v, 0x047e, 0);
    V20Simulation_Step(&v, .01f);
    assert((V20Simulation_Status(&v) & 0x71u) == 0x31u);
    V20Simulation_Command(&v, 0x047f, 8192);
    V20Simulation_Step(&v, 1);
    assert(v.enabled && v.actual_hz > 0);
    v.off3 = true;
    V20Simulation_Step(&v, 1);
    assert(!v.enabled && !(V20Simulation_Status(&v) & 0x20u));
    v.off3 = false;
    V20Simulation_Command(&v, 0x047f, 8192);
    V20Simulation_Step(&v, 1);
    assert(!v.enabled); /* ON is not a fresh edge after inhibit. */
    V20Simulation_Command(&v, 0x047e, 0);
    v.fault = true;
    V20Simulation_Command(&v, 0x04fe, 0);
    assert(!v.fault && !(v.control & 1u));
    v.fault = v.persistent_fault = true;
    V20Simulation_Command(&v, 0x047e, 0);
    V20Simulation_Command(&v, 0x04fe, 0);
    assert(v.fault);
    v.fault = v.persistent_fault = false;
    v.off2 = true;
    V20Simulation_Step(&v, .01f);
    assert(!(V20Simulation_Status(&v) & 0x10u));
    V20Simulation_Init(&v);
    V20Simulation_Command(&v, 0x047f, 8192);
    V20Simulation_Step(&v, 1);
    float hz = v.actual_hz;
    V20Simulation_Command(&v, 0x047e, 0);
    V20Simulation_Step(&v, .1f);
    assert(!v.enabled && v.actual_hz < hz && v.actual_hz > 0);
    V20Simulation_Step(&v, 10);
    assert(v.actual_hz == 0);
}

/* Lose exactly one established heartbeat, preserving the fake's applied RUN.
 * Every assertion uses the production driver's public API. */
static MotorRequest lost_heartbeat(void)
{
    boot();
    MotorRequest r = request(true, 30);
    assert(V20Modbus_Arm());
    fake.status = 0x0237;
    pump(&r, 35);
    assert(status().operation_enabled && status().run_authorized);
    unsigned runs = fake.run_commands;
    while (fake.run_commands == runs)
        step(&r, true, true);
    fake.rx_size = fake.rx_offset = 0;
    for (unsigned n = 0; n < 12 && !status().write_verification_pending; ++n)
        step(&r, true, true);
    assert(status().write_verification_pending);
    assert(!status().communication_ok && !status().control_word_acknowledged_valid);
    assert(status().recovery.write_ack_timeouts == 1);
    assert(status().recovery.original_write.tx_bytes == 13);
    assert(status().recovery.original_write.expected_rx_bytes == 8);
    return r;
}

/* Garble exactly one established RUN write reply: 1 = CRC error, 2 = UART
 * parity error with the reply bytes left in the RX buffer. */
static MotorRequest corrupted_heartbeat(unsigned kind)
{
    boot();
    MotorRequest r = request(true, 30);
    assert(V20Modbus_Arm());
    fake.status = 0x0237;
    pump(&r, 35);
    assert(status().operation_enabled && status().run_authorized);
    unsigned runs = fake.run_commands;
    while (fake.run_commands == runs)
        step(&r, true, true);
    if (kind == 1)
        fake.rx[fake.rx_size - 1] ^= 1;
    else
        injected_uart_event = UART_PARITY_ERR;
    for (unsigned n = 0; n < 12 && !status().write_verification_pending; ++n)
        step(&r, true, true);
    assert(status().write_verification_pending && !status().run_locked);
    assert(status().recovery.write_ack_corrupted == 1 && status().recovery.write_ack_timeouts == 0);
    assert(status().recovery.original_write.result ==
           (kind == 1 ? V20_COMM_CRC_ERROR : V20_COMM_UART_RX_FAILED));
    return r;
}

static void test_corrupted_write_ack_readback(void)
{
    for (unsigned kind = 1; kind <= 2; ++kind)
        for (unsigned fail = 0; fail < 2; ++fail)
        {
            MotorRequest r = corrupted_heartbeat(kind);
            unsigned runs = fake.run_commands, reads = fake.reads;
            fake.damage = fail ? 1 : 0; /* Lose the readback reply too. */
            for (unsigned n = 0; n < 45 && status().write_verification_pending; ++n)
            {
                step(&r, true, true);
                assert(fake.run_commands == runs); /* RUN is never replayed blindly. */
            }
            MotorStatus after = status();
            assert(!after.write_verification_pending && fake.reads == reads + 1);
            /* Leftover bytes of the garbled reply were drained, never decoded. */
            assert(kind == 1 || after.late_replies >= 1);
            if (!fail)
            {
                assert(after.communication_ok && !after.run_locked && after.final_comm_errors == 0);
                assert(after.recovery.write_readback_recovered == 1);
                pump(&r, 30);
                assert(fake.run_commands > runs && !status().run_locked); /* Run continues. */
            }
            else
            {
                /* Readback lost too, still inside the comm-loss window: no
                 * latch; the next cyclic write re-sends RUN and is ACKed. */
                assert(!after.run_locked && after.communication_ok && after.final_comm_errors == 0);
                assert(after.recovery.write_readback_failed == 1);
                assert(after.recovery.transport_errors_tolerated == 1);
                for (unsigned n = 0; n < 40 && !status().control_word_acknowledged_valid; ++n)
                    step(&r, true, true);
                assert(fake.run_commands > runs && status().control_word_acknowledged_valid);
                assert(!status().run_locked);
            }
        }
}

/* A write counts as a deadline miss only beyond V20_WRITE_MISS_TOLERANCE_US;
 * the lateness itself stays visible to the microsecond. */
static void test_write_miss_tolerance(void)
{
    for (unsigned late_ms = 1; late_ms <= 3; late_ms += 2)
    {
        boot();
        MotorRequest r = request(true, 30);
        assert(V20Modbus_Arm());
        fake.status = 0x0237;
        pump(&r, 35);
        const uint32_t misses_before = status().bus.write_deadline_misses;
        unsigned over = 0, exact = 0;
        for (unsigned cycle = 0; cycle < 20; ++cycle)
        {
            unsigned runs = fake.run_commands;
            while (fake.run_commands == runs)
            {
                step(&r, true, true);
                if (fake.run_commands != runs &&
                    status().bus.write_lateness_us > V20_WRITE_MISS_TOLERANCE_US)
                    over++;
            }
            pump(&r, 9); /* Next write is due 10 ms after this point. */
            runs = fake.run_commands;
            now_us += (int64_t)late_ms * 1000;
            step(&r, true, true);
            if (fake.run_commands != runs)
            {
                const uint32_t lateness = status().bus.write_lateness_us;
                exact += lateness == late_ms * 1000u;
                over += lateness > V20_WRITE_MISS_TOLERANCE_US;
            }
        }
        const MotorStatus m = status();
        assert(exact > 0 && !m.run_locked);
        assert(m.bus.write_deadline_misses - misses_before == over);
        if (late_ms == 1)
            assert(m.bus.max_write_lateness_us >= 1000u);
        else
            assert(over >= exact);
    }
    puts("PASS 1 ms write lateness is not a miss, 3 ms is");
}

static MotorRequest established_run(void)
{
    boot();
    MotorRequest r = request(true, 30);
    assert(V20Modbus_Arm());
    fake.status = 0x0237;
    pump(&r, 35);
    assert(status().operation_enabled && status().run_authorized && !status().run_locked);
    return r;
}

static void wait_for_run_write(MotorRequest *r)
{
    unsigned runs = fake.run_commands;
    while (fake.run_commands == runs)
        step(r, true, true);
}

static void expect_run_acknowledged(MotorRequest *r, unsigned runs_before)
{
    for (unsigned n = 0; n < 40 && !status().control_word_acknowledged_valid; ++n)
        step(r, true, true);
    assert(fake.run_commands > runs_before && status().control_word_acknowledged_valid);
    assert(status().control_word_acknowledged == 0x047f && !status().run_locked);
}

/* V20_COMM_LOSS_TIMEOUT_MS: transport errors are tolerated until no valid
 * reply has arrived for the window, then latch exactly as before. */
static void test_comm_loss_window(void)
{
    /* Timeout on the very first RUN write after arming (bench F#2). */
    boot();
    MotorRequest r = request(true, 30);
    assert(V20Modbus_Arm());
    wait_for_run_write(&r);
    unsigned failed_runs = fake.run_commands;
    fake.rx_size = fake.rx_offset = 0;
    pump(&r, 10);
    assert(!status().run_locked && status().communication_ok && status().run_authorized);
    assert(status().recovery.transport_errors_tolerated == 1);
    expect_run_acknowledged(&r, failed_runs);

    /* Parity error on a RUN write with a changed setpoint (bench F#5). */
    r = established_run();
    r.output = 60;
    wait_for_run_write(&r);
    failed_runs = fake.run_commands;
    injected_uart_event = UART_PARITY_ERR;
    pump(&r, 10);
    assert(!status().run_locked && status().communication_ok);
    assert(status().recovery.transport_errors_tolerated == 1);
    expect_run_acknowledged(&r, failed_runs);
    assert(fake.hsw == 9830); /* Current absolute setpoint, 60 %. */

    /* Two consecutive failures inside the window, then recovery (bench F#3). */
    r = established_run();
    r.output = 60;
    wait_for_run_write(&r);
    failed_runs = fake.run_commands;
    injected_uart_event = UART_PARITY_ERR;
    pump(&r, 10);
    assert(status().recovery.transport_errors_tolerated == 1);
    /* Garble the next reply as well (read or write). Each failure costs its
     * detection time plus the 160 ms late-reply quarantine, so two timeouts
     * in a row (2 x 240 ms) can already exhaust the 500 ms window. */
    fake.damage = 5;
    for (unsigned n = 0; n < 40 && status().recovery.transport_errors_tolerated < 2; ++n)
        step(&r, true, true);
    assert(status().recovery.transport_errors_tolerated == 2);
    assert(!status().run_locked && status().communication_ok);
    assert(status().last_success_age_ms < V20_COMM_LOSS_TIMEOUT_MS);
    expect_run_acknowledged(&r, failed_runs);

    /* A dead link latches when the window expires, not before, and then
     * sends OFF1 without any further RUN. */
    r = established_run();
    fake.fail_read = true;
    unsigned runs_at_lock = 0;
    for (unsigned n = 0; n < 100 && !status().run_locked; ++n)
    {
        step(&r, true, true);
        /* During a readback communication_ok is 0 by design; the state
         * machine tolerates that through write_verification_pending. */
        if (status().last_success_age_ms < V20_COMM_LOSS_TIMEOUT_MS)
            assert(!status().run_locked &&
                   (status().communication_ok || status().write_verification_pending));
        runs_at_lock = fake.run_commands;
    }
    MotorStatus m = status();
    assert(m.run_locked && !m.communication_ok && m.final_comm_errors == 1);
    assert(m.last_success_age_ms >= V20_COMM_LOSS_TIMEOUT_MS &&
           m.last_success_age_ms <=
               V20_COMM_LOSS_TIMEOUT_MS + V20_COMMAND_PERIOD_MS + V20_RESPONSE_TIMEOUT_MS);
    pump(&r, 40);
    assert(fake.run_commands == runs_at_lock && fake.stw == 0x047e && !V20Modbus_Arm());
    fake.fail_read = false;

    /* A stop inside the window: OFF1 as soon as the bus allows, never RUN. */
    r = established_run();
    r.output = 60;
    wait_for_run_write(&r);
    fake.rx_size = fake.rx_offset = 0;
    pump(&r, 10);
    assert(!status().run_locked && status().recovery.transport_errors_tolerated == 1);
    const unsigned runs = fake.run_commands;
    const int64_t stop_us = now_us;
    V20Modbus_Disarm();
    r.run = false;
    for (unsigned n = 0; n < 40 && fake.stw != 0x047e; ++n)
        step(&r, true, true);
    assert(fake.stw == 0x047e && fake.run_commands == runs);
    assert(now_us - stop_us <= (int64_t)(V20_LATE_REPLY_QUARANTINE_MS * 1000u + CONTROL_PERIOD_US));
    pump(&r, 60);
    assert(fake.run_commands == runs && !status().run_authorized);

    /* A Modbus exception on a RUN write is never tolerated. */
    r = established_run();
    r.output = 60;
    wait_for_run_write(&r);
    fake.rx[1] = (uint8_t)(fake.rx[1] | 0x80);
    fake.rx[2] = 2;
    const uint16_t crc = V20Modbus_Crc16(fake.rx, 3);
    fake.rx[3] = (uint8_t)crc;
    fake.rx[4] = (uint8_t)(crc >> 8);
    fake.rx_size = 5;
    fake.rx_offset = 0;
    step(&r, true, true);
    m = status();
    assert(m.run_locked && m.last_error == V20_COMM_MODBUS_EXCEPTION);
    assert(m.recovery.transport_errors_tolerated == 0);
    puts("PASS 500 ms comm-loss window: first-RUN timeout, parity with new setpoint, two failures "
         "tolerated; dead link latches at the window; STOP sends OFF1, never RUN; exception "
         "immediate");
}

/* Owner decision 2026-12-09: a lost OFF1 reply during a stop is tolerated
 * inside the comm-loss window; OFF1 is re-sent, never RUN. */
static void test_off1_loss_during_stop(void)
{
    /* Lost OFF1 reply while ramping down (bench F#6): no 0202, OFF1 re-sent
     * and acknowledged, the stop completes. */
    MotorRequest r = established_run();
    fake.actual = 8192;
    const unsigned runs = fake.run_commands;
    const int64_t stop_us = now_us;
    V20Modbus_Disarm();
    r.run = false;
    r.permissive = true;
    unsigned commands = fake.commands;
    while (fake.commands == commands)
        step(&r, true, true);
    assert(fake.stw == 0x047e);
    fake.rx_size = fake.rx_offset = 0;
    pump(&r, 10);
    MotorStatus m = status();
    assert(!m.run_locked && m.communication_ok && m.recovery.transport_errors_tolerated == 1);
    commands = fake.commands;
    for (unsigned n = 0; n < 40 && !status().control_word_acknowledged_valid; ++n)
        step(&r, true, true);
    assert(fake.commands > commands && fake.stw == 0x047e);
    assert(status().control_word_acknowledged_valid && status().control_word_acknowledged == 0x047e);
    fake.actual = 0;
    fake.status = 0x0231; /* Ramp-down finished: ready, not operating. */
    for (unsigned n = 0; n < 40 && !V20Modbus_StopConfirmed(stop_us, .1f); ++n)
        step(&r, true, true);
    assert(V20Modbus_StopConfirmed(stop_us, .1f) && !status().run_locked);
    assert(fake.run_commands == runs);

    /* Dead link during STOP: OFF1 keeps being re-sent, 0202 latches at the
     * window, and RUN is never sent. */
    r = established_run();
    fake.actual = 8192;
    const unsigned dead_runs = fake.run_commands;
    V20Modbus_Disarm();
    r.run = false;
    r.permissive = true;
    fake.fail_read = true;
    const unsigned dead_commands = fake.commands;
    for (unsigned n = 0; n < 100 && !status().run_locked; ++n)
    {
        step(&r, true, true);
        assert(fake.run_commands == dead_runs && (fake.commands == dead_commands ||
                                                  fake.stw == 0x047e));
        if (status().last_success_age_ms < V20_COMM_LOSS_TIMEOUT_MS)
            assert(!status().run_locked && status().communication_ok);
    }
    m = status();
    assert(m.run_locked && m.final_comm_errors == 1);
    assert(m.last_success_age_ms >= V20_COMM_LOSS_TIMEOUT_MS &&
           m.last_success_age_ms <=
               V20_COMM_LOSS_TIMEOUT_MS + V20_COMMAND_PERIOD_MS + V20_RESPONSE_TIMEOUT_MS);
    assert(fake.commands >= dead_commands + 2); /* OFF1 re-sent inside the window. */
    const unsigned at_lock = fake.commands;
    pump(&r, 40);
    assert(fake.commands > at_lock && fake.stw == 0x047e && fake.run_commands == dead_runs);
    assert(!V20Modbus_Arm());
    fake.fail_read = false;

    /* E-stop (safety loss) during a tolerated OFF1 loss: OFF1 only. */
    r = established_run();
    const unsigned estop_runs = fake.run_commands;
    V20Modbus_Disarm();
    r.run = false;
    commands = fake.commands;
    while (fake.commands == commands)
        step(&r, true, true);
    fake.rx_size = fake.rx_offset = 0;
    for (unsigned n = 0; n < 30; ++n)
    {
        step(&r, true, false);
        assert(fake.run_commands == estop_runs && fake.stw == 0x047e);
    }
    assert(!status().run_authorized);
    puts("PASS lost OFF1 reply tolerated and re-sent during stop; dead link latches at 500 ms; "
         "no RUN; E-stop OFF1 only");
}

static void test_heartbeat_readback(void)
{
    for (unsigned damage = 0; damage <= 3; ++damage)
    {
        MotorRequest r = lost_heartbeat();
        unsigned runs = fake.run_commands, reads = fake.reads;
        MotorStatus before = status();
        fake.damage = damage == 1 ? 1 : damage == 2 ? 5 : damage == 3 ? 3 : 0;
        for (unsigned n = 0; n < 45 && status().write_verification_pending; ++n)
        {
            step(&r, true, true);
            assert(fake.run_commands == runs);
        }
        MotorStatus after = status();
        assert(!after.write_verification_pending && fake.reads == reads + 1);
        assert(after.valid_writes == before.valid_writes);
        assert(after.last_valid_process_data_ms == before.last_valid_process_data_ms);
        assert(!after.control_word_acknowledged_valid); /* Read is never a write ACK. */
        if (damage == 0)
        {
            assert(after.communication_ok && !after.run_locked);
            assert(after.recovery.write_readback_recovered == 1 && after.final_comm_errors == 0);
        }
        else if (damage == 3)
        {
            /* A Modbus exception on the readback still latches at once. */
            assert(after.run_locked && after.final_comm_errors == 1);
            assert(after.recovery.write_readback_failed == 1 && !V20Modbus_Arm());
        }
        else
        {
            /* A transport failure of the readback is tolerated inside the
             * comm-loss window; the run continues and RUN stays unconfirmed. */
            assert(!after.run_locked && after.communication_ok && after.final_comm_errors == 0);
            assert(after.recovery.write_readback_failed == 1);
            assert(after.recovery.transport_errors_tolerated == 1);
        }
    }
    /* Fresh Modbus replies with unsafe drive state cannot recover RUN. */
    const uint16_t unsafe[] = {0x023f, 0x0233, 0x0227, 0x0217, 0x0277, 0x0037};
    for (unsigned n = 0; n < sizeof(unsafe) / sizeof(unsafe[0]); ++n)
    {
        MotorRequest r = lost_heartbeat();
        fake.status = unsafe[n];
        unsigned runs = fake.run_commands;
        while (status().write_verification_pending)
            step(&r, true, true);
        assert(status().run_locked && fake.run_commands == runs);
        assert(status().recovery.write_readback_failed == 1);
    }
}

static void test_readback_full_response_window(void)
{
    MotorRequest r = lost_heartbeat();
    unsigned runs = fake.run_commands;
    fake.response_delay_us = 70000;
    while (status().write_verification_pending)
    {
        step(&r, true, true);
        assert(fake.run_commands == runs);
    }
    assert(status().recovery.write_readback_recovered == 1);
}

static void test_repeated_ambiguity_requires_new_ack(void)
{
    MotorRequest r = lost_heartbeat();
    while (status().write_verification_pending)
        step(&r, true, true);
    assert(status().recovery.write_readback_recovered == 1);
    unsigned runs = fake.run_commands;
    while (fake.run_commands == runs)
        step(&r, true, true);
    fake.rx_size = fake.rx_offset = 0;
    pump(&r, 10);
    /* No second readback without a new ACK; the comm-loss window tolerates
     * it instead, and RUN is re-sent until acknowledged. */
    assert(!status().run_locked && status().recovery.write_readback_attempts == 1);
    assert(status().recovery.transport_errors_tolerated == 1);
    runs = fake.run_commands;
    for (unsigned n = 0; n < 40 && !status().control_word_acknowledged_valid; ++n)
        step(&r, true, true);
    assert(fake.run_commands > runs && status().control_word_acknowledged_valid);
}

static void test_heartbeat_cancellation(void)
{
    /* Cancellation both during quarantine and after READ_STATUS was sent. */
    for (unsigned phase = 0; phase < 2; ++phase)
        for (unsigned reason = 0; reason < 6; ++reason)
        {
            MotorRequest r = lost_heartbeat();
            if (phase)
            {
                unsigned reads = fake.reads;
                while (fake.reads == reads)
                    step(&r, true, true);
            }
            unsigned runs = fake.run_commands;
            if (reason == 0)
            {
                V20Modbus_Disarm();
                r.run = false;
            }
            if (reason == 1)
                r.output = 40;
            if (reason == 2)
                r.epoch++;
            if (reason == 3)
                r.permissive = false;
            if (reason == 4)
                r.coast = true;
            step(&r, true, reason != 5); /* physical E-stop safety loss */
            assert(!status().write_verification_pending && status().run_locked);
            pump(&r, 70);
            assert(fake.run_commands == runs && !V20Modbus_Arm());
        }
    MotorRequest r = lost_heartbeat();
    unsigned runs = fake.run_commands;
    /* A late write echo is drained, never treated as the status read. */
    uint8_t late[] = {1, 16, 0, 99, 0, 2, 0, 0};
    uint16_t crc = V20Modbus_Crc16(late, 6);
    late[6] = (uint8_t)crc;
    late[7] = (uint8_t)(crc >> 8);
    memcpy(fake.rx, late, sizeof(late));
    fake.rx_size = sizeof(late);
    fake.rx_offset = 0;
    step(&r, true, true);
    assert(status().write_verification_pending && status().late_replies == 1);
    while (status().write_verification_pending)
    {
        step(&r, true, true);
        assert(fake.run_commands == runs);
    }
    assert(status().recovery.write_readback_recovered + status().recovery.write_readback_failed ==
           1);
    assert(status().valid_writes > 0 && !status().control_word_acknowledged_valid);

    r = lost_heartbeat();
    runs = fake.run_commands;
    now_us += 400000; /* Scheduling stall consumes watchdog/status budget. */
    step(&r, true, true);
    assert(status().run_locked && !status().write_verification_pending);
    pump(&r, 80);
    assert(fake.run_commands == runs);
}

static void test_changed_hsw_missing_ack(void)
{
    boot();
    MotorRequest r = request(true, 50);
    assert(V20Modbus_Arm());
    fake.status = 0x0237;
    pump(&r, 35);
    r.output = 60;
    unsigned runs = fake.run_commands;
    while (fake.run_commands == runs)
        step(&r, true, true);
    fake.rx_size = fake.rx_offset = 0;
    pump(&r, 10);
    /* Bench case 2026-12-09 (0202 during the ramp): a changed setpoint is not
     * readback-eligible, so the comm-loss window tolerates it and the current
     * absolute STW/HSW is re-sent until acknowledged. */
    assert(!status().run_locked && !status().write_verification_pending);
    assert(status().recovery.write_readback_attempts == 0);
    assert(status().recovery.transport_errors_tolerated == 1 && status().communication_ok);
    runs = fake.run_commands;
    for (unsigned n = 0; n < 40 && !status().control_word_acknowledged_valid; ++n)
        step(&r, true, true);
    assert(fake.run_commands > runs && status().control_word_acknowledged_valid);
    assert(status().control_word_acknowledged == 0x047f && fake.hsw == 9830); /* 60 % */
}

static void test_verification_state_machine(void)
{
    MachineInputs i = inputs();
    StateMachine m = {.state = STATE_RUNNING, .reset_accepted = true};
    i.drive_operation_enabled = i.v20_status_valid = true;
    i.drive_write_verification_pending = true;
    i.drive_communication_ok = i.drive_ok = false;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_RUNNING && m.permissive);
    i.stop = true;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_STOP);
    m = (StateMachine){.state = STATE_RUNNING};
    i.stop = false;
    i.safety.estop_pressed = true;
    StateMachine_Step(&m, &i);
    assert(m.fault == FAULT_EMERGENCY_STOP && !m.permissive);
    i.safety.estop_pressed = false;
    i.drive_write_verification_pending = false;
    StateMachine_Step(&m, &i);
    assert(m.state == STATE_FAULT); /* release alone never resets */
    m = (StateMachine){.state = STATE_STARTING};
    i.drive_write_verification_pending = true;
    StateMachine_Step(&m, &i);
    assert(m.fault == FAULT_MODBUS); /* no START inferred from uncertainty */
    m = (StateMachine){.state = STATE_RUNNING};
    i.drive_fault = true;
    StateMachine_Step(&m, &i);
    assert(m.fault == FAULT_VFD);
}

static void test_heartbeat_entry_budget_and_stale_status(void)
{
    for (unsigned stale = 0; stale < 2; ++stale)
    {
        boot();
        MotorRequest r = request(true, 30);
        assert(V20Modbus_Arm());
        fake.status = 0x0237;
        pump(&r, 35);
        unsigned runs = fake.run_commands;
        while (fake.run_commands == runs)
            step(&r, true, true);
        fake.rx_size = fake.rx_offset = 0;
        now_us += stale ? (int64_t)MOTOR_STATUS_TIMEOUT_MS * 1000 : 160000;
        step(&r, true, true);
        /* No readback without budget. A 160 ms stall stays inside the
         * comm-loss window (tolerated); a stale link latches at once. */
        assert(!status().write_verification_pending);
        assert(status().recovery.write_readback_attempts == 0);
        assert(status().run_locked == (stale != 0));
        assert(stale || status().recovery.transport_errors_tolerated == 1);
    }
}

int main(void)
{
    test_verification_state_machine();
    test_heartbeat_entry_budget_and_stale_status();
    test_heartbeat_readback();
    test_corrupted_write_ack_readback();
    test_comm_loss_window();
    test_off1_loss_during_stop();
    test_write_miss_tolerance();
    test_readback_full_response_window();
    test_repeated_ambiguity_requires_new_ack();
    test_heartbeat_cancellation();
    test_changed_hsw_missing_ack();
    test_safe_stop_after_fault();
    test_enabled_feedback_and_delayed_reply();
    test_fault_ack_gate();
    test_startup_reset_gate();
    test_state_phases();
    test_model();
    puts("PASS STOP retries/run lock, delayed replies, fresh enabled/stop feedback, reboot, gated "
         "fault ACK, phases, independent drive model");
    return 0;
}
