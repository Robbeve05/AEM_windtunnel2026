/* Author: R.E. van Eekelen. Real read-only command handling, no automatic verbose detail. */
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "FaultRecorder.h"
#include "TaskData.h"
static char output[16384];
static unsigned capture_used, detail_calls;
static jmp_buf done;
static TickType_t test_tick = 100;
static bool publish_pitot_during_peek;
static int capture_printf(const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    int n = vsnprintf(output + capture_used, sizeof(output) - capture_used, format, ap);
    va_end(ap);
    assert(n >= 0 && (size_t)n < sizeof(output) - capture_used);
    capture_used += (unsigned)n;
    return n;
}
static int capture_puts(const char *text)
{
    return capture_printf("%s\n", text);
}
static int capture_fputs(const char *text, FILE *stream)
{
    (void)stream;
    return capture_printf("%s", text);
}
#define printf capture_printf
#define puts capture_puts
#define fputs capture_fputs
#include "../../../ESP32/src/FaultDiagnosticsTask.c"
#undef printf
#undef puts
#undef fputs
static Queue q, mq, pq;
QueueHandle_t telemetry = &q, motor_status = &mq, pitot_samples = &pq;
static bool pitot_published;
TickType_t xTaskGetTickCount(void)
{
    return test_tick;
}
const char *V20Modbus_ErrorName(V20CommError error)
{
    (void)error;
    return "TIMEOUT";
}
const char *V20Modbus_OperationName(V20Operation operation)
{
    (void)operation;
    return "WRITE_CONTROL";
}
int xQueuePeek(QueueHandle_t queue, void *out, TickType_t wait)
{
    assert(wait == 0);
    if (queue == pitot_samples)
    {
        if (!pitot_published)
            return pdFALSE;
        if (publish_pitot_during_peek)
        {
            ((PitotSample *)pq.data)->tick = (TickType_t)(test_tick + 1u);
            test_tick++;
            publish_pitot_during_peek = false;
        }
        memcpy(out, pq.data, sizeof(PitotSample));
    }
    else if (queue == motor_status)
        memcpy(out, mq.data, sizeof(MotorStatus));
    else
    {
        assert(queue == telemetry);
        memcpy(out, q.data, sizeof(Telemetry));
    }
    return pdTRUE;
}
size_t FaultSnapshot_Format(const FirstFaultSnapshot *fault, char *buffer, size_t size)
{
    assert(fault->valid && size > 20);
    detail_calls++;
    memcpy(buffer, "FULL_CAPTURED_DETAIL\n", sizeof("FULL_CAPTURED_DETAIL\n"));
    return strlen(buffer);
}
int fcntl(int fd, int command, ...)
{
    assert(fd == 0 && (command == F_GETFL || command == F_SETFL));
    return 0;
}
int read(int fd, void *buffer, size_t size)
{
    assert(fd == 0 && size == 1);
    (void)buffer;
    return 0;
}
void vTaskDelay(TickType_t ticks)
{
    assert(ticks == 100);
    longjmp(done, 1);
}
int main(void)
{
    FaultRecorder_Reset();
    MachineInputs in = {.now_ms = 100,
                        .manual_mode = true,
                        .safety = {.valid = true, .tick_ms = 101, .snapshot_sequence = 8}};
    FaultRecorder_Capture(FAULT_INTERLOCK, STATE_READY, &in, SAFETY_SNAPSHOT_STALE);
    Telemetry state = {0};
    state.first_fault.valid = true;
    state.first_fault.code = FAULT_INTERLOCK;
    state.first_fault.triggering_inputs = in;
    memcpy(q.data, &state, sizeof(state));
    if (!setjmp(done))
        FaultDiagnosticsTask(NULL);
    assert(strstr(output, "F#1") && strstr(output, "age=INVALID(raw=4294967295)"));
    assert(!detail_calls && !strstr(output, "FULL_CAPTURED_DETAIL"));
    capture_used = 0;
    output[0] = 0;
    Command("FAULT?");
    Command("FAULT HISTORY");
    assert(!detail_calls && strstr(output, "episode=active"));
    Command("START");
    assert(FaultRecorder_Count() == 1); /* Unknown commands have no effect. */
    Command("FAULT DETAIL");
    assert(detail_calls == 1 && strstr(output, "FULL_CAPTURED_DETAIL"));
    state.first_fault.triggering_inputs.now_ms++;
    memcpy(q.data, &state, sizeof(state));
    Command("FAULT DETAIL");
    assert(detail_calls == 1 && strstr(output, "full detail unavailable"));
    MotorStatus motor = {0};
    motor.recovery =
        (ModbusRecoveryDiagnostics){.write_ack_timeouts = 1,
                                    .write_readback_attempts = 1,
                                    .write_readback_recovered = 1,
                                    .failure_reason = "NONE",
                                    .status_word = 0xeb37,
                                    .actual_hz = 15,
                                    .elapsed_ms = 180,
                                    .watchdog_budget_ms = 320,
                                    .original_write = {.tx_bytes = 13, .expected_rx_bytes = 8}};
    memcpy(mq.data, &motor, sizeof(motor));
    bool initialized = false;
    SystemState_t last_state = STATE_INIT;
    OperatingMode last_mode = MODE_AUTO;
    FaultReason_t last_fault = FAULT_NONE;
    TickType_t last_tick = 0;
    PrintLiveStatus(&initialized, &last_state, &last_mode, &last_fault, &last_tick);
    assert(
        strstr(output, "MODBUS_RECOVERY operation=WRITE_CONTROL reason=TIMEOUT readback=SUCCESS"));
    assert(strstr(output, "tx_bytes=13 expected_rx=8"));
    capture_used = 0;
    output[0] = 0;
    PrintLiveStatus(&initialized, &last_state, &last_mode, &last_fault, &last_tick);
    assert(!strstr(output, "MODBUS_RECOVERY")); /* completion reported once */
    assert(!strstr(output, "PITOT "));          /* No Pitot publication yet: no line. */
    /* Live PITOT line: held measurement, latest attempt busy, age from last valid. */
    PitotSample pitot = {.value = 12.5f,
                         .pressure_pa = 95.7f,
                         .tick = 60,
                         .attempt_tick = 100,
                         .valid = true,
                         .result = PITOT_ACQ_I2C_BUSY,
                         .status_bits = 255,
                         .consecutive_failures = 4,
                         .acquisition_us = 35};
    pitot.result_counts[PITOT_ACQ_I2C_BUSY] = 7;
    pitot.result_counts[PITOT_ACQ_I2C_NACK] = 2;
    memcpy(pq.data, &pitot, sizeof(pitot));
    pitot_published = true;
    capture_used = 0;
    output[0] = 0;
    last_state = STATE_WAIT; /* State change forces the LIVE block. */
    PrintLiveStatus(&initialized, &last_state, &last_mode, &last_fault, &last_tick);
    assert(strstr(output, "PITOT pitot_address=0x28 pitot_sensor_ok=1 pitot_reject_reason=NONE"));
    assert(
        strstr(output, "pitot_acquisition_ok=0 pitot_i2c_result=BUSY pitot_last_result=I2C_BUSY") &&
        strstr(output, "pitot_age_ms=40 "));
    assert(strstr(output, "pitot_consecutive_failures=4 ") &&
           strstr(output, "pitot_i2c_busy=7 pitot_i2c_nack=2 "));
    /* A producer may publish a sample after the console's periodic timestamp
     * was read. Freshness must use a tick captured after the queue snapshot. */
    pitot.tick = 101;
    memcpy(pq.data, &pitot, sizeof(pitot));
    test_tick = 100;
    publish_pitot_during_peek = true;
    capture_used = 0;
    output[0] = 0;
    last_state = STATE_WAIT;
    PrintLiveStatus(&initialized, &last_state, &last_mode, &last_fault, &last_tick);
    assert(strstr(output, "pitot_sensor_ok=1 pitot_reject_reason=NONE") &&
           strstr(output, "pitot_age_ms=0 "));
    /* SENSOR fault evidence states the exact rejection reason. */
    state.first_fault.code = FAULT_SENSOR;
    state.first_fault.triggering_inputs.now_ms = 500;
    state.first_fault.pitot = pitot;
    state.first_fault.pitot_reject_reason = PITOT_REJECT_EXPIRED;
    state.first_fault.pitot_age_ms = 151;
    state.first_fault.output_unhealthy_event = (OutputDiagnosticEvent){.valid = true,
                                                                       .bus_result = 2u,
                                                                       .driver_error = -1,
                                                                       .ack_valid = false,
                                                                       .requested_image = 0xfe,
                                                                       .confirmed_image = 0xff,
                                                                       .duration_us = 1750};
    memcpy(q.data, &state, sizeof(state));
    FaultRecord sensor_record = {0};
    sensor_record.now_ms = 500;
    sensor_record.reason = FAULT_SENSOR;
    capture_used = 0;
    output[0] = 0;
    PrintFaultEvidence(&sensor_record);
    assert(strstr(output, "FAULT_PITOT pitot_address=0x28 reject_reason=EXPIRED "
                          "pitot_i2c_result=BUSY last_result=I2C_BUSY"));
    assert(strstr(output, "pitot_age_ms=151 timeout_ms=150"));
    assert(
        strstr(output,
               "FAULT_OUTPUT output_i2c_result=NACK output_i2c_raw_error=-1 output_ack_valid=0") &&
        strstr(output,
               "output_requested_image=254 output_confirmed_image=255 output_transaction_us=1750"));
    puts("PASS compact default, FAULT?/HISTORY/DETAIL, retained decision and no live-data "
         "substitution, live PITOT line, SENSOR rejection reason");
    return 0;
}
