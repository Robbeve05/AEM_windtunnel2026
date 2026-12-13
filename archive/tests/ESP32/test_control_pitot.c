/* Real ControlTask + real PressureSensors, deterministic I2C and UART/RTOS fakes. */
#define main existing_control_test_suite
#include "test_control.c"
#undef main
#include "I2CBus.h"
static uint16_t raw_count = 8192;
static uint8_t status_bits;
static bool read_failure;
static uint32_t bus_us = 2000;
static I2CBusResult fail_result = I2C_RESULT_NACK;
bool I2CBus_TryReadOnceObserved(uint8_t address, uint8_t *bytes, size_t size,
                                I2CTransactionEvent *event)
{
    assert(address == PITOT_ADDRESS && size == 4 && event);
    pitot_reads++;
    fake_us += bus_us;
    bytes[0] = (uint8_t)((status_bits << 6) | (raw_count >> 8));
    bytes[1] = (uint8_t)raw_count;
    bytes[2] = 0x80;
    bytes[3] = 0;
    *event = (I2CTransactionEvent){.timestamp_us = (uint64_t)fake_us,
                                   .result = read_failure ? fail_result : I2C_RESULT_OK};
    return !read_failure;
}
static void running_context(ControlContext *c)
{
    healthy_context(c);
    c->machine.state = STATE_RUNNING;
    c->motor.operation_enabled = true;
}
int main(void)
{
    const unsigned sizes[] = {sizeof(PiCommand),   sizeof(PitotSample),      sizeof(MotorRequest),
                              sizeof(MotorStatus), sizeof(Telemetry),        sizeof(SafetySnapshot),
                              sizeof(PiHeartbeat), sizeof(PressureTapSample)};
    for (unsigned i = 0; i < 8; i++)
        q[i].size = sizes[i];
    assert(PressureSensors_Init());
    ControlContext c;
    healthy_context(&c);
    fake_us = 1000000;
    c.machine.state = STATE_WAIT;
    for (unsigned i = 0; i < 200; i++)
    {
        fake_us += 10000;
        Control_AcquirePitot(&c);
        assert(!c.sample.valid);
    }
    healthy_context(&c);
    c.machine.state = STATE_RUNNING;
    c.motor.operation_enabled = true;
    raw_count = 8292;
    unsigned before = pitot_reads;
    c.started_us = fake_us;
    Control_AcquirePitot(&c);
    assert(pitot_reads == before + 1 && c.sample.valid && c.sample.value > 0);
    assert(((PitotSample *)q[1].data)->sequence == c.sample.sequence);
    ((PitotSample *)q[1].data)->value = 999; /* Queue poison cannot affect local feedback. */
    float pv = c.sample.value;
    Control_UpdateController(&c);
    assert(c.controller.previous_measurement == pv && c.controller.previous_measurement != 999);
    drive.bus.task_service_us = V20_SERVICE_BUDGET_US - 1; /* Independent owner timing snapshot. */
    Control_UpdateMotor(&c);
    Control_UpdateDiagnostics(&c);
    assert(c.status.pitot_acquisition_us == 2000 && c.status.execution_us == 2000 &&
           !c.status.overruns);
    assert(c.status.service_us == 0 && c.motor.bus.task_service_us == 4999);
    /* A single missed acquisition (busy, NACK, timeout, stale status) holds the
     * fresh measurement: speed feedback stays healthy, no SENSOR fault. */
    const I2CBusResult misses[] = {I2C_RESULT_BUSY, I2C_RESULT_NACK, I2C_RESULT_TIMEOUT};
    for (unsigned miss = 0; miss < 4; miss++)
    {
        running_context(&c);
        status_bits = 0;
        read_failure = false;
        Control_AcquirePitot(&c);
        assert(c.sample.valid && c.status.sensor_ok);
        const PitotSample good = c.sample;
        status_bits = miss == 3 ? 2 : 0;
        read_failure = miss < 3;
        fail_result = miss < 3 ? misses[miss] : I2C_RESULT_OK;
        before = pitot_reads;
        Control_AcquirePitot(&c);
        assert(pitot_reads == before + 1 && c.sample.valid && !c.sample.acquisition_ok &&
               c.status.sensor_ok);
        assert(c.sample.tick == good.tick && c.sample.value == good.value &&
               c.sample.consecutive_failures == 1);
        assert(c.sample.result == (miss == 0   ? PITOT_ACQ_I2C_BUSY
                                   : miss == 1 ? PITOT_ACQ_I2C_NACK
                                   : miss == 2 ? PITOT_ACQ_I2C_TIMEOUT
                                               : PITOT_ACQ_STATUS_STALE));
        assert(c.status.pitot_reject_reason == PITOT_REJECT_NONE &&
               ((PitotSample *)q[1].data)->valid);
        Control_UpdateController(&c);
        assert(c.machine.state == STATE_RUNNING && c.machine.fault != FAULT_SENSOR);
    }
    /* Sensor diagnostic status rejects the measurement at once: safe SENSOR fault
     * with the exact reason in the first-fault snapshot. */
    running_context(&c);
    c.controller.integral = 12;
    status_bits = 3;
    read_failure = false;
    Control_AcquirePitot(&c);
    assert(!c.sample.valid && !c.status.sensor_ok && !((PitotSample *)q[1].data)->valid);
    assert(c.status.pitot_reject_reason == PITOT_REJECT_SENSOR_DIAGNOSTIC);
    Control_UpdateController(&c);
    assert(c.machine.state == STATE_FAULT && c.machine.fault == FAULT_SENSOR);
    assert(!c.controller.previous_valid && c.controller.integral == 0);
    assert(c.status.first_fault.valid &&
           c.status.first_fault.pitot_reject_reason == PITOT_REJECT_SENSOR_DIAGNOSTIC);
    assert(c.status.first_fault.pitot.status_bits == 3);
    /* Repeated misses inside SENSOR_TIMEOUT_MS keep RUNNING; genuine loss
     * (disconnection) faults exactly when the held measurement expires. */
    running_context(&c);
    status_bits = 0;
    read_failure = false;
    Control_AcquirePitot(&c);
    assert(c.sample.valid && c.status.sensor_ok);
    const TickType_t last_valid = c.sample.tick;
    read_failure = true;
    fail_result = I2C_RESULT_NACK;
    unsigned cycles = 0;
    for (;;)
    {
        fake_us += 10000 - bus_us;
        cycles++;
        Control_AcquirePitot(&c);
        Control_UpdateController(&c);
        const uint32_t age = (uint32_t)(c.now_tick - last_valid);
        if (age < SENSOR_TIMEOUT_MS)
        {
            assert(c.status.sensor_ok && c.machine.state == STATE_RUNNING);
            continue;
        }
        assert(!c.status.sensor_ok && c.status.pitot_reject_reason == PITOT_REJECT_EXPIRED);
        assert(c.machine.state == STATE_FAULT && c.machine.fault == FAULT_SENSOR);
        assert(c.status.first_fault.pitot_reject_reason == PITOT_REJECT_EXPIRED);
        assert(c.status.first_fault.pitot_age_ms >= SENSOR_TIMEOUT_MS &&
               c.status.first_fault.pitot.result == PITOT_ACQ_I2C_NACK);
        break;
    }
    assert(cycles == SENSOR_TIMEOUT_MS / 10u);
    char detail[8192];
    assert(FaultSnapshot_Format(&c.status.first_fault, detail, sizeof(detail)));
    assert(strstr(detail, " pitot_reject_reason=EXPIRED ") &&
           strstr(detail, " pitot_address=0x28 ") &&
           strstr(detail, " pitot_i2c_result=NACK pitot_acquisition_result=I2C_NACK ") &&
           strstr(detail, " pitot_i2c_nack="));
    FirstFaultSnapshot output_fault = c.status.first_fault;
    output_fault.output_unhealthy_event = (OutputDiagnosticEvent){.valid = true,
                                                                  .bus_result = I2C_RESULT_TIMEOUT,
                                                                  .driver_error = -1,
                                                                  .ack_valid = false,
                                                                  .requested_image = 0xfe,
                                                                  .confirmed_image = 0xff,
                                                                  .duration_us = 10000};
    assert(FaultSnapshot_Format(&output_fault, detail, sizeof(detail)) > 0);
    assert(strstr(detail, "output_i2c_result=TIMEOUT output_i2c_raw_error=") &&
           strstr(detail,
                  "output_ack_valid=0 output_requested_image=254 output_confirmed_image=255") &&
           strstr(detail, "output_transaction_us=10000"));
    /* Expired Pitot in MANUAL stays rejected (never reused) but optional there. */
    healthy_context(&c);
    c.machine.state = STATE_RUNNING;
    c.status.mode = MODE_MANUAL;
    c.motor.tick = c.now_tick;
    c.status.manual_hz = 20;
    read_failure = true;
    c.heartbeat.tick = xTaskGetTickCount();
    Control_AcquirePitot(&c);
    c.safety.tick_ms = c.now_ms;
    c.motor.tick = c.now_tick;
    c.motor.operation_enabled = true;
    Control_CheckSafety(&c);
    Control_UpdateStateMachine(&c);
    Control_UpdateController(&c);
    assert(!c.status.sensor_ok && c.status.pitot_reject_reason == PITOT_REJECT_EXPIRED);
    assert(PressureSensors_PitotRejectReason((PitotSample *)q[1].data, c.now_tick, NULL) ==
           PITOT_REJECT_EXPIRED);
    assert(!c.controller.previous_valid);
    assert(c.machine.fault == FAULT_NONE);
    assert(c.machine.state == STATE_RUNNING && c.frequency_running);
    /* Restore a latched fault for the no-restart regression below. */
    StateMachine_Fault(&c.machine, FAULT_SENSOR, c.now_ms);
    /* Sensor reconnection restores healthy feedback but never restarts. */
    read_failure = false;
    status_bits = 0;
    unsigned previous_arms = arms;
    Control_AcquirePitot(&c);
    Control_UpdateController(&c);
    assert(c.sample.valid && c.status.sensor_ok && c.sample.consecutive_failures == 0);
    assert(c.machine.state == STATE_FAULT && arms == previous_arms);
    /* Pitot is read in every state: STOP, E-stop and FAULT still acquire. */
    c.stop = true;
    before = pitot_reads;
    uint32_t seq = c.sample.sequence;
    Control_AcquirePitot(&c);
    assert(pitot_reads == before + 1 && c.sample.sequence == seq + 1 && c.sample.valid);
    assert(c.stop && c.machine.state == STATE_FAULT);
    c.stop = false;
    c.safety.estop_pressed = true;
    Control_AcquirePitot(&c);
    assert(pitot_reads == before + 2 && c.sample.valid);
    /* Same total-cycle guard detects an intentionally over-budget fake. */
    c.safety.estop_pressed = false;
    c.started_us = fake_us;
    bus_us = 10000;
    Control_AcquirePitot(&c);
    Control_UpdateMotor(&c);
    Control_UpdateDiagnostics(&c);
    assert(c.status.execution_us >= 10000 && c.status.overruns);
    /* Reproduce the second-peek race: baseline produced UINT32_MAX. */
    healthy_context(&c);
    c.status.mode = MODE_MANUAL;
    fake_us = 7000000;
    bus_us = 0;
    SafetySnapshot fresh = healthy();
    fresh.tick_ms = 7000;
    fresh.snapshot_sequence = 42;
    xQueueOverwrite(safety_status, &fresh);
    publish_safety_during_read = true;
    Control_AcquirePitot(&c);
    assert(c.now_ms == 7001 && c.safety.tick_ms == 7001 && c.safety.snapshot_sequence == 43);
    assert(SafetyTime_Fresh(&c.safety, c.now_ms));
    assert(c.now_ms - c.safety.tick_ms == 0);
    puts("PASS concurrent final safety publication cannot underflow control age");
    puts("PASS same-cycle real Pitot -> ISA, no queue feedback, one read, single "
         "busy/NACK/timeout/stale miss held without fault, diagnostic fault immediate, expiry "
         "fault at SENSOR_TIMEOUT_MS with snapshot reason, reconnection without restart, STOP "
         "bypass, modeled 2000us control with independent 4999us Modbus, overrun latch");
    return 0;
}
