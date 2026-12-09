///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * FaultDiagnosticsTask.c
 *
 * Low-priority compact fault output and read-only serial commands.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// System includes

#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

///////////////////////////////////////////////////////////////////////////////
// FreeRTOS includes

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "AppConfig.h"
#include "FaultRecorder.h"
#include "FaultCodeRegistry.h"
#include "FaultSnapshot.h"
#include "I2CBus.h"
#include "PressureSensors.h"
#include "V20Modbus.h"
#include "TaskData.h"
#include "TaskQueues.h"

///////////////////////////////////////////////////////////////////////////////
// Function prototypes

static void PrintRecord(const FaultRecord *record);
static void PrintFaultEvidence(const FaultRecord *record);
static void PrintLiveStatus(bool *initialized, MachineState *last_state, OperatingMode *last_mode,
                            FaultReason *last_fault, TickType_t *last_periodic_tick);
static const char *CodeDescription(uint16_t code);
static void Command(const char *command);
static void PrintTaskCpu(void);

///////////////////////////////////////////////////////////////////////////////
// Module-specific functionality

///////////////////////////////////////////////////////////////////////////////
// CodeDescription()

static const char *CodeDescription(uint16_t code)
{
    switch (code)
    {
#define FAULT(reason, number, description)                                                         \
    case number:                                                                                   \
        return description;
#define INTERLOCK(bit, number, description)                                                        \
    case number:                                                                                   \
        return description;
        FAULT_CODE_REGISTRY(FAULT, INTERLOCK)
#undef FAULT
#undef INTERLOCK
    default:
        return "Unknown fault code";
    }
}

///////////////////////////////////////////////////////////////////////////////
// PrintFaultEvidence()

static void PrintFaultEvidence(const FaultRecord *record)
{
    /* Telemetry is a large structure: keep the copy off the task stack. */
    static Telemetry snapshot;
    if (xQueuePeek(telemetry, &snapshot, 0) != pdTRUE)
        return;

    const FirstFaultSnapshot *f = &snapshot.first_fault;
    if (!f->valid || f->triggering_inputs.now_ms != record->now_ms ||
        f->code != (FaultReason)record->reason)
    {
        puts("FAULT_DETAIL automatic_full_snapshot_unavailable (use FAULT DETAIL)");
        return;
    }
    printf("FAULT_DETAIL reason=%s source=%s interlock_mask=0x%08lx"
           " safety_age_ms=%lu safety_valid=%u relay=%u stop_ok=%u outputs_ok=%u"
           " do1_req=%u do1_ack=%u do1_ack_valid=%u\n",
           FaultReason_Name(f->code), f->source ? f->source : "unknown",
           (unsigned long)f->interlock_reason, (unsigned long)f->safety_age_ms,
           (unsigned)f->safety.valid, (unsigned)f->safety.relay_ok, (unsigned)f->safety.stop_ok,
           (unsigned)f->safety.outputs_ok, (unsigned)f->do1_requested,
           (unsigned)f->do1_acknowledged, (unsigned)f->do1_valid);
    if (f->output_unhealthy_event.valid)
    {
        const OutputDiagnosticEvent *output_event = &f->output_unhealthy_event;
        printf("FAULT_OUTPUT output_i2c_result=%s output_i2c_raw_error=%d"
               " output_ack_valid=%u output_requested_image=%u"
               " output_confirmed_image=%u output_transaction_us=%lu\n",
               I2CBus_ResultName(output_event->bus_result), output_event->driver_error,
               (unsigned)output_event->ack_valid, (unsigned)output_event->requested_image,
               (unsigned)output_event->confirmed_image, (unsigned long)output_event->duration_us);
    }
    printf("FAULT_DRIVE v20_status=0x%04x actual_hz=%.2f"
           " modbus_errors=%lu timeouts=%lu last_operation=%u last_result=%u\n",
           (unsigned)f->motor.status, (double)f->motor.actual_hz, (unsigned long)f->motor.errors,
           (unsigned long)f->motor.timeouts, (unsigned)f->motor.transaction.type,
           (unsigned)f->motor.transaction.result);
    if (f->code == FAULT_SENSOR)
    {
        /* Exact reason the speed feedback was rejected at the decision. */
        const PitotSample *p = &f->pitot;
        printf(
            "FAULT_PITOT pitot_address=0x%02x reject_reason=%s pitot_i2c_result=%s last_result=%s"
            " pitot_valid=%u pitot_acquisition_ok=%u pitot_pressure_pa=%.3f"
            " pitot_velocity_ms=%.3f pitot_age_ms=%lu timeout_ms=%u"
            " pitot_consecutive_failures=%lu pitot_i2c_busy=%lu pitot_i2c_nack=%lu"
            " pitot_i2c_timeout=%lu pitot_i2c_driver=%lu pitot_status_stale=%lu"
            " pitot_status_diagnostic=%lu pitot_invalid_pressure=%lu"
            " pitot_status_bits=%u pitot_acquisition_us=%lu\n",
            (unsigned)PITOT_ADDRESS, PressureSensors_PitotRejectName(f->pitot_reject_reason),
            PressureSensors_PitotI2CResultName(p->result),
            PressureSensors_PitotResultName(p->result), (unsigned)p->valid,
            (unsigned)p->acquisition_ok, (double)p->pressure_pa, (double)p->value,
            (unsigned long)f->pitot_age_ms, (unsigned)SENSOR_TIMEOUT_MS,
            (unsigned long)p->consecutive_failures,
            (unsigned long)p->result_counts[PITOT_ACQ_I2C_BUSY],
            (unsigned long)p->result_counts[PITOT_ACQ_I2C_NACK],
            (unsigned long)p->result_counts[PITOT_ACQ_I2C_TIMEOUT],
            (unsigned long)p->result_counts[PITOT_ACQ_I2C_DRIVER],
            (unsigned long)p->result_counts[PITOT_ACQ_STATUS_STALE],
            (unsigned long)p->result_counts[PITOT_ACQ_STATUS_DIAGNOSTIC],
            (unsigned long)p->result_counts[PITOT_ACQ_INVALID_PRESSURE], (unsigned)p->status_bits,
            (unsigned long)p->acquisition_us);
    }
    if (f->code == FAULT_MODBUS)
    {
        const ModbusTransactionDiagnostics *t = &f->motor.transaction;
        printf("FAULT_MODBUS operation=%s result=%s register=%u"
               " tx_bytes=%u rx_bytes=%u expected_rx=%u pending=%u unconfirmed_write=%u"
               " request_ms=%lu deadline_ms=%lu completed_ms=%lu first_rx_ms=%lu last_rx_ms=%lu\n",
               V20Modbus_OperationName((V20Operation)t->type),
               V20Modbus_ErrorName((V20CommError)t->result), (unsigned)t->pdu_address,
               (unsigned)t->tx_bytes, (unsigned)t->rx_bytes, (unsigned)t->expected_rx_bytes,
               (unsigned)t->pending, (unsigned)t->write_unconfirmed, (unsigned long)t->start_ms,
               (unsigned long)t->deadline_ms, (unsigned long)t->completed_ms,
               (unsigned long)t->first_rx_ms, (unsigned long)t->last_rx_ms);
        printf("FAULT_MODBUS_TIMING enqueue_us=%lu max_service_gap_us=%lu"
               " deadline_late_us=%lu uart_flags=0x%lx discarded_before_tx=%lu"
               " retries=%lu recovered=%lu final_errors=%lu"
               " last_success_age_ms=%lu write_deadline_misses=%lu tolerated=%lu"
               " comm_loss_timeout_ms=%u\n",
               (unsigned long)t->enqueue_us, (unsigned long)t->max_service_gap_us,
               (unsigned long)t->deadline_lateness_us, (unsigned long)t->uart_error_flags,
               (unsigned long)t->discarded_before_tx, (unsigned long)f->motor.retries,
               (unsigned long)f->motor.recovered_transactions,
               (unsigned long)f->motor.final_comm_errors,
               (unsigned long)f->motor.last_success_age_ms,
               (unsigned long)f->motor.bus.write_deadline_misses,
               (unsigned long)f->motor.recovery.transport_errors_tolerated,
               (unsigned)V20_COMM_LOSS_TIMEOUT_MS);
        printf("FAULT_MODBUS_TASK service_max_us=%lu gap_max_us=%lu jitter_max_us=%lu"
               " first_rx_us=%lu write_late_max_us=%lu blockers=0x%lx"
               " busy_delays=%lu recovery_delays=%lu silence_delays=%lu\n",
               (unsigned long)f->motor.bus.task_service_max_us,
               (unsigned long)f->motor.bus.task_service_gap_max_us,
               (unsigned long)f->motor.bus.task_jitter_max_us,
               (unsigned long)t->first_rx_latency_us,
               (unsigned long)f->motor.bus.max_write_lateness_us,
               (unsigned long)f->motor.bus.last_write_blockers,
               (unsigned long)f->motor.bus.write_busy_delays,
               (unsigned long)f->motor.bus.write_recovery_delays,
               (unsigned long)f->motor.bus.write_silence_delays);
        /* A response timeout on a write cannot establish whether the drive
         * accepted the command. Preserve the run lock and OFF2 response. */
    }
}

///////////////////////////////////////////////////////////////////////////////
// PrintLiveStatus()

static void PrintLiveStatus(bool *initialized, MachineState *last_state, OperatingMode *last_mode,
                            FaultReason *last_fault, TickType_t *last_periodic_tick)
{
    static Telemetry state;
    static MotorStatus motor;
    if (xQueuePeek(telemetry, &state, 0) != pdTRUE)
        return;
    static uint32_t reported_recoveries;
    if (xQueuePeek(motor_status, &motor, 0) == pdTRUE)
    {
        const ModbusRecoveryDiagnostics *r = &motor.recovery;
        const uint32_t completed = r->write_readback_recovered + r->write_readback_failed;
        if (completed != reported_recoveries)
        {
            reported_recoveries = completed;
            printf("MODBUS_RECOVERY operation=WRITE_CONTROL reason=%s readback=%s"
                   " failure_reason=%s status_word=0x%04x actual_hz=%.2f elapsed_ms=%lu"
                   " watchdog_budget_ms=%lu write_ack_timeouts=%lu write_ack_corrupted=%lu"
                   " write_readback_attempts=%lu"
                   " write_readback_recovered=%lu write_readback_failed=%lu"
                   " tx_bytes=%u expected_rx=%u\n",
                   V20Modbus_ErrorName((V20CommError)r->original_write.result),
                   r->failure_reason && strcmp(r->failure_reason, "NONE") == 0 ? "SUCCESS"
                                                                               : "FAILED",
                   r->failure_reason ? r->failure_reason : "UNKNOWN", (unsigned)r->status_word,
                   (double)r->actual_hz, (unsigned long)r->elapsed_ms,
                   (unsigned long)r->watchdog_budget_ms, (unsigned long)r->write_ack_timeouts,
                   (unsigned long)r->write_ack_corrupted, (unsigned long)r->write_readback_attempts,
                   (unsigned long)r->write_readback_recovered,
                   (unsigned long)r->write_readback_failed, (unsigned)r->original_write.tx_bytes,
                   (unsigned)r->original_write.expected_rx_bytes);
        }
    }
    const TickType_t now = xTaskGetTickCount();
    const bool changed = !*initialized || state.state != *last_state || state.mode != *last_mode ||
                         state.fault != *last_fault;
    if (changed)
    {
        printf("STATE state=%s mode=%s fault=%s last_fault=%s\n", StateMachine_Name(state.state),
               state.mode == MODE_MANUAL ? "MANUAL" : "AUTO", FaultReason_Name(state.fault),
               FaultReason_Name(state.last_fault));
        *initialized = true;
        *last_state = state.state;
        *last_mode = state.mode;
        *last_fault = state.fault;
    }
    if (!changed && (TickType_t)(now - *last_periodic_tick) < pdMS_TO_TICKS(5000))
        return;
    *last_periodic_tick = now;
    memset(&motor, 0, sizeof(motor));
    (void)xQueuePeek(motor_status, &motor, 0);
    printf("LIVE state=%s mode=%s pi=%u sensor=%u safety=%u relay=%u outputs=%u"
           " v20_status=0x%04x v20_comm=%u v20_link=%u modbus_timing_fault=%u"
           " hz_cmd=%.2f hz_actual=%.2f"
           " mb_errors=%lu mb_timeouts=%lu mb_retries=%lu mb_final=%lu uart_flags=0x%lx"
           " ctrl_us=%lu jitter_us=%lu missed=%lu\n",
           StateMachine_Name(state.state), state.mode == MODE_MANUAL ? "MANUAL" : "AUTO",
           (unsigned)state.pi_ok, (unsigned)state.sensor_ok, (unsigned)state.safety.valid,
           (unsigned)state.safety.relay_ok, (unsigned)state.safety.outputs_ok,
           (unsigned)motor.status, (unsigned)motor.communication_ok, (unsigned)motor.link_ok,
           (unsigned)motor.modbus_timing_fault, (double)state.applied_hz, (double)motor.actual_hz,
           (unsigned long)motor.errors, (unsigned long)motor.timeouts, (unsigned long)motor.retries,
           (unsigned long)motor.final_comm_errors, (unsigned long)motor.bus.uart_error_flags,
           (unsigned long)state.execution_us, (unsigned long)state.max_jitter_us,
           (unsigned long)state.missed_deadlines);
    static PitotSample pitot;
    if (xQueuePeek(pitot_samples, &pitot, 0) == pdTRUE)
    {
        const TickType_t pitot_now = xTaskGetTickCount();
        uint32_t age_ms = 0;
        const PitotRejectReason reason =
            PressureSensors_PitotRejectReason(&pitot, pitot_now, &age_ms);
        printf("PITOT pitot_address=0x%02x pitot_sensor_ok=%u pitot_reject_reason=%s"
               " pitot_valid=%u pitot_acquisition_ok=%u pitot_i2c_result=%s pitot_last_result=%s"
               " pitot_pressure_pa=%.3f pitot_velocity_ms=%.3f pitot_age_ms=%lu"
               " pitot_consecutive_failures=%lu pitot_consecutive_failures_max=%lu"
               " pitot_i2c_busy=%lu pitot_i2c_nack=%lu pitot_i2c_timeout=%lu"
               " pitot_status_stale=%lu pitot_status_diagnostic=%lu pitot_invalid_pressure=%lu"
               " pitot_status_bits=%u pitot_acquisition_us=%lu\n",
               (unsigned)PITOT_ADDRESS, (unsigned)(reason == PITOT_REJECT_NONE),
               PressureSensors_PitotRejectName(reason), (unsigned)pitot.valid,
               (unsigned)pitot.acquisition_ok, PressureSensors_PitotI2CResultName(pitot.result),
               PressureSensors_PitotResultName(pitot.result), (double)pitot.pressure_pa,
               (double)pitot.value, (unsigned long)age_ms,
               (unsigned long)pitot.consecutive_failures,
               (unsigned long)pitot.max_consecutive_failures,
               (unsigned long)pitot.result_counts[PITOT_ACQ_I2C_BUSY],
               (unsigned long)pitot.result_counts[PITOT_ACQ_I2C_NACK],
               (unsigned long)pitot.result_counts[PITOT_ACQ_I2C_TIMEOUT],
               (unsigned long)pitot.result_counts[PITOT_ACQ_STATUS_STALE],
               (unsigned long)pitot.result_counts[PITOT_ACQ_STATUS_DIAGNOSTIC],
               (unsigned long)pitot.result_counts[PITOT_ACQ_INVALID_PRESSURE],
               (unsigned)pitot.status_bits, (unsigned long)pitot.acquisition_us);
    }
    printf(
        "MODBUS_TIMING period_ms=%u task_us=%lu task_max_us=%lu service_gap_max_us=%lu"
        " jitter_max_us=%lu task_overruns=%lu stack_free_bytes=%lu"
        " first_rx_us=%lu first_rx_max_us=%lu rtt_us=%lu"
        " write_cycle_us=%lu write_misses=%lu write_late_us=%lu write_late_max_us=%lu"
        " late_over_tick=%lu blockers=0x%lx busy_delays=%lu recovery_delays=%lu "
        "silence_delays=%lu\n",
        (unsigned)V20_COMMAND_PERIOD_MS, (unsigned long)motor.bus.task_service_us,
        (unsigned long)motor.bus.task_service_max_us,
        (unsigned long)motor.bus.task_service_gap_max_us,
        (unsigned long)motor.bus.task_jitter_max_us, (unsigned long)motor.bus.task_overruns,
        (unsigned long)motor.bus.task_stack_free_bytes,
        (unsigned long)motor.transaction.first_rx_latency_us,
        (unsigned long)motor.bus.max_first_rx_latency_us, (unsigned long)motor.transaction.rtt_us,
        (unsigned long)motor.bus.write_cycle_us, (unsigned long)motor.bus.write_deadline_misses,
        (unsigned long)motor.bus.write_lateness_us, (unsigned long)motor.bus.max_write_lateness_us,
        (unsigned long)motor.bus.write_late_over_tick, (unsigned long)motor.bus.last_write_blockers,
        (unsigned long)motor.bus.write_busy_delays, (unsigned long)motor.bus.write_recovery_delays,
        (unsigned long)motor.bus.write_silence_delays);
    PrintTaskCpu();
}

///////////////////////////////////////////////////////////////////////////////
// PrintTaskCpu()

/*
 * Prints CPU time per task over the last LIVE interval, so a task that takes
 * core 1 away from ModbusTask/ControlTask can be identified on the bench.
 * Runs at priority 1 every 5 s; static buffers, no allocation.
 */
static void PrintTaskCpu(void)
{
#if TASK_CPU_DIAGNOSTICS_ENABLED && (configUSE_TRACE_FACILITY == 1) &&                             \
    (configGENERATE_RUN_TIME_STATS == 1) && (configTASKLIST_INCLUDE_COREID == 1)
    enum
    {
        TASK_CPU_MAX_TASKS = 32
    };
    static TaskStatus_t tasks[TASK_CPU_MAX_TASKS];
    static struct
    {
        TaskHandle_t handle;
        configRUN_TIME_COUNTER_TYPE runtime;
    } previous[TASK_CPU_MAX_TASKS];
    static unsigned previous_count;
    static configRUN_TIME_COUNTER_TYPE previous_total;
    configRUN_TIME_COUNTER_TYPE total = 0;
    const UBaseType_t count = uxTaskGetSystemState(tasks, TASK_CPU_MAX_TASKS, &total);
    if (count == 0)
        return;
    const configRUN_TIME_COUNTER_TYPE window = total - previous_total;
    for (UBaseType_t i = 0; i < count && window > 0 && previous_count > 0; ++i)
    {
        configRUN_TIME_COUNTER_TYPE before = tasks[i].ulRunTimeCounter;
        for (unsigned j = 0; j < previous_count; ++j)
            if (previous[j].handle == tasks[i].xHandle)
            {
                before = previous[j].runtime;
                break;
            }
        /* Per-core share in permille of one core over the interval. */
        const uint64_t used = (uint64_t)(tasks[i].ulRunTimeCounter - before);
        printf("TASK_CPU task=%s core=%d prio=%u cpu_permille=%lu stack_free_bytes=%lu\n",
               tasks[i].pcTaskName, tasks[i].xCoreID == tskNO_AFFINITY ? -1 : (int)tasks[i].xCoreID,
               (unsigned)tasks[i].uxCurrentPriority, (unsigned long)(used * 1000u / window),
               (unsigned long)tasks[i].usStackHighWaterMark);
    }
    previous_count = count;
    for (UBaseType_t i = 0; i < count; ++i)
    {
        previous[i].handle = tasks[i].xHandle;
        previous[i].runtime = tasks[i].ulRunTimeCounter;
    }
    previous_total = total;
#endif
}

///////////////////////////////////////////////////////////////////////////////
// PrintRecord()

static void PrintRecord(const FaultRecord *r)
{
    static char age[32];
    if (r->flags & FAULT_RECORD_AGE_VALID)
        (void)snprintf(age, sizeof(age), "%lu", (unsigned long)r->age_ms);
    else
        (void)snprintf(age, sizeof(age), "INVALID(raw=%lu)", (unsigned long)r->age_ms);
    printf("F#%lu t=%lu code=%04x name=\"%s\" state=%s mode=%s detail=%04lx now=%lu tick=%lu "
           "age=%s timeout=%u safety_seq=%lu valid=%u\n",
           (unsigned long)r->sequence, (unsigned long)r->now_ms, r->code, CodeDescription(r->code),
           StateMachine_Name((MachineState)r->previous_state), r->manual_mode ? "MANUAL" : "AUTO",
           (unsigned long)r->detail, (unsigned long)r->now_ms, (unsigned long)r->safety_tick_ms,
           age, r->timeout_ms, (unsigned long)r->safety_sequence,
           !!(r->flags & FAULT_RECORD_SAFETY_VALID));
}

///////////////////////////////////////////////////////////////////////////////
// Command()

static void Command(const char *command)
{
    FaultRecord record;
    bool active;
    if (!strcmp(command, "FAULT?"))
    {
        if (FaultRecorder_First(&record, &active))
        {
            printf("FAULT episode=%s\n", active ? "active" : "archived");
            PrintRecord(&record);
        }
        else
            puts("FAULT none");
    }
    else if (!strcmp(command, "FAULT HISTORY"))
    {
        uint32_t cursor = 0, lost;
        for (unsigned i = 0;
             i < FAULT_RECORD_CAPACITY && FaultRecorder_ReadAfter(cursor, &record, &lost); ++i)
        {
            if (lost)
                printf("FAULT history_overwritten=%lu\n", (unsigned long)lost);
            PrintRecord(&record);
            cursor = record.sequence;
        }
    }
    else if (!strcmp(command, "FAULT DETAIL"))
    {
        static Telemetry state;
        static char detail[6144];
        if (!FaultRecorder_First(&record, &active))
        {
            puts("FAULT none");
            return;
        }
        PrintRecord(&record);
        if (xQueuePeek(telemetry, &state, 0) == pdTRUE && state.first_fault.valid &&
            state.first_fault.triggering_inputs.now_ms == record.now_ms &&
            state.first_fault.code == (FaultReason)record.reason)
        {
            if (FaultSnapshot_Format(&state.first_fault, detail, sizeof(detail)))
                fputs(detail, stdout);
        }
        else
            puts("FAULT full detail unavailable; compact decision retained in history");
    }
}

///////////////////////////////////////////////////////////////////////////////
// FaultDiagnosticsTask()

void FaultDiagnosticsTask(void *argument)
{
    (void)argument;
    uint32_t cursor = 0;
    bool state_initialized = false;
    MachineState last_state = STATE_INIT;
    OperatingMode last_mode = MODE_MANUAL;
    FaultReason last_fault = FAULT_NONE;
    TickType_t last_periodic_tick = 0;
    static char line[32];
    unsigned used = 0;
    bool overflow = false;
    int flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    bool serial_available = flags >= 0 && fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK) == 0;
    if (!serial_available)
        puts("FAULT console input unavailable; compact output remains active");
    for (;;)
    {
        FaultRecord record;
        uint32_t lost;
        for (unsigned i = 0;
             i < FAULT_RECORD_CAPACITY && FaultRecorder_ReadAfter(cursor, &record, &lost); ++i)
        {
            if (lost)
                printf("FAULT output_lost=%lu\n", (unsigned long)lost);
            PrintRecord(&record);
            PrintFaultEvidence(&record);
            cursor = record.sequence;
        }
        PrintLiveStatus(&state_initialized, &last_state, &last_mode, &last_fault,
                        &last_periodic_tick);
        for (unsigned i = 0; serial_available && i < 64; ++i)
        {
            char c;
            if (read(STDIN_FILENO, &c, 1) != 1)
                break;
            if (c == '\n' || c == '\r')
            {
                if (!overflow && used)
                {
                    line[used] = 0;
                    Command(line);
                }
                used = 0;
                overflow = false;
            }
            else if (!overflow && used < sizeof(line) - 1)
                line[used++] = c;
            else
                overflow = true;
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
