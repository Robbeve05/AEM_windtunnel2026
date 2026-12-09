///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * ModbusTask.c
 *
 * Owns UART transactions at 1 ms cadence; never runs the control algorithm.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// System includes

#include "esp_err.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

///////////////////////////////////////////////////////////////////////////////
// FreeRTOS includes

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "AppConfig.h"
#include "ModbusTask.h"
#include "SafetyIO.h"
#include "SafetyTime.h"
#include "TaskQueues.h"
#include "V20Modbus.h"

///////////////////////////////////////////////////////////////////////////////
// Local definitions

_Static_assert(pdMS_TO_TICKS(MODBUS_TASK_PERIOD_MS) > 0, "Modbus needs a nonzero tick period");
#ifdef ESP_PLATFORM
_Static_assert(configTICK_RATE_HZ == 1000, "Modbus service requires the configured 1 ms tick");
#endif

///////////////////////////////////////////////////////////////////////////////
// File-local data structures

typedef struct
{
    bool disarm, recheck, fault_ack, arm;
    uint32_t arm_epoch, reset_generation;
    int64_t arm_us, start_us, stop_us;
    float stop_hz;
} ModbusActions;

typedef struct
{
    bool initialized, can_arm, can_ack, start_confirmed, stop_confirmed;
    int64_t published_us, start_us, stop_us;
    float stop_hz;
} ModbusFeedback;

///////////////////////////////////////////////////////////////////////////////
// File-local variables

/* Short scalar copies only under this lock. No UART, queue, GPIO, wait or
 * formatting operation may execute inside it. The UART context has one owner. */
static portMUX_TYPE mailbox_lock = portMUX_INITIALIZER_UNLOCKED;
static ModbusActions actions;
static ModbusFeedback feedback;
static MotorStatus owner_status;
static bool driver_initialized, command_fault, execution_fault, inhibit_seen;
static int64_t last_init_attempt_us = -1000000, previous_service_us;
static uint32_t max_service_us, max_service_gap_us, max_jitter_us, overruns, stack_free_bytes;
static int64_t last_stack_sample_us;

///////////////////////////////////////////////////////////////////////////////
// Function prototypes

static void ModbusTask_Cycle(void);
static void ModbusTask_ClearArm(const ModbusActions *observed);
static bool ModbusTask_FeedbackFresh(int64_t observed_us);

///////////////////////////////////////////////////////////////////////////////
// Initialization

///////////////////////////////////////////////////////////////////////////////
// ModbusTask_IsReady()

/* Query only: UART installation/retries belong exclusively to ModbusTask. */
bool ModbusTask_IsReady(void)
{
    const int64_t observed_us = esp_timer_get_time();
    portENTER_CRITICAL(&mailbox_lock);
    const bool ready = feedback.initialized && ModbusTask_FeedbackFresh(observed_us);
    portEXIT_CRITICAL(&mailbox_lock);
    return ready;
}

///////////////////////////////////////////////////////////////////////////////
// Module-specific functionality

///////////////////////////////////////////////////////////////////////////////
// ModbusTask_FeedbackFresh()

/* Called with mailbox_lock held. Same 50 ms bound as existing demand freshness. */
static bool ModbusTask_FeedbackFresh(int64_t observed_us)
{
    return feedback.published_us > 0 && observed_us >= feedback.published_us &&
           observed_us - feedback.published_us < (int64_t)CONTROL_CLOCK_TIMEOUT_MS * 1000;
}

///////////////////////////////////////////////////////////////////////////////
// ModbusTask_GetStatus()

void ModbusTask_GetStatus(MotorStatus *status)
{
    if (!status)
        return;
    memset(status, 0, sizeof(*status));
    const bool available = xQueuePeek(motor_status, status, 0) == pdTRUE;
    portENTER_CRITICAL(&mailbox_lock);
    const bool resetting = status->bus.task_reset_generation != actions.reset_generation;
    portEXIT_CRITICAL(&mailbox_lock);
    /* An explicit physical RESET is in transit. A new overrun after the owner
     * processes RESET is published again; run/communication locks stay intact. */
    if (resetting)
    {
        status->modbus_timing_fault = false;
        status->run_locked = true;
        status->ready = status->run_authorized = status->write_verification_pending = false;
    }
    if (!available || (uint32_t)(esp_timer_get_time() / 1000) - status->bus.task_published_ms >=
                          CONTROL_CLOCK_TIMEOUT_MS)
    {
        status->communication_ok = status->link_ok = status->ok = status->ready =
            status->run_authorized = false;
        status->run_locked = true;
        status->write_verification_pending = false;
    }
}

///////////////////////////////////////////////////////////////////////////////
// ModbusTask_Arm()

bool ModbusTask_Arm(uint32_t epoch)
{
    const int64_t observed_us = esp_timer_get_time();
    portENTER_CRITICAL(&mailbox_lock);
    const bool allowed = ModbusTask_FeedbackFresh(observed_us) && feedback.can_arm &&
                         !actions.disarm && !actions.recheck;
    if (allowed)
    {
        actions.arm = true;
        actions.arm_epoch = epoch;
        actions.arm_us = observed_us;
        feedback.start_confirmed = false;
    }
    portEXIT_CRITICAL(&mailbox_lock);
    return allowed;
}

///////////////////////////////////////////////////////////////////////////////
// ModbusTask_Disarm()

void ModbusTask_Disarm(void)
{
    portENTER_CRITICAL(&mailbox_lock);
    actions.disarm = true;
    actions.arm = false;
    feedback.can_arm = feedback.start_confirmed = feedback.stop_confirmed = false;
    portEXIT_CRITICAL(&mailbox_lock);
}

///////////////////////////////////////////////////////////////////////////////
// ModbusTask_RequestRecheck()

void ModbusTask_RequestRecheck(void)
{
    portENTER_CRITICAL(&mailbox_lock);
    actions.disarm = actions.recheck = true;
    actions.reset_generation++;
    actions.arm = false;
    feedback.can_arm = feedback.start_confirmed = feedback.stop_confirmed = false;
    portEXIT_CRITICAL(&mailbox_lock);
}

///////////////////////////////////////////////////////////////////////////////
// ModbusTask_RequestFaultAck()

bool ModbusTask_RequestFaultAck(void)
{
    const int64_t observed_us = esp_timer_get_time();
    portENTER_CRITICAL(&mailbox_lock);
    const bool allowed = ModbusTask_FeedbackFresh(observed_us) && feedback.can_ack;
    if (allowed)
        actions.fault_ack = true;
    portEXIT_CRITICAL(&mailbox_lock);
    return allowed;
}

///////////////////////////////////////////////////////////////////////////////
// ModbusTask_StartConfirmed()

bool ModbusTask_StartConfirmed(int64_t entered_us)
{
    const int64_t observed_us = esp_timer_get_time();
    portENTER_CRITICAL(&mailbox_lock);
    actions.start_us = entered_us;
    const bool confirmed = ModbusTask_FeedbackFresh(observed_us) &&
                           feedback.start_us == entered_us && feedback.start_confirmed &&
                           !actions.disarm && !actions.recheck;
    portEXIT_CRITICAL(&mailbox_lock);
    return confirmed;
}

///////////////////////////////////////////////////////////////////////////////
// ModbusTask_StopConfirmed()

bool ModbusTask_StopConfirmed(int64_t entered_us, float maximum_hz)
{
    if (!isfinite(maximum_hz) || maximum_hz < 0)
        return false;
    const int64_t observed_us = esp_timer_get_time();
    portENTER_CRITICAL(&mailbox_lock);
    actions.stop_us = entered_us;
    actions.stop_hz = maximum_hz;
    const bool confirmed = ModbusTask_FeedbackFresh(observed_us) &&
                           feedback.stop_us == entered_us && feedback.stop_hz == maximum_hz &&
                           feedback.stop_confirmed && !actions.disarm && !actions.recheck;
    portEXIT_CRITICAL(&mailbox_lock);
    return confirmed;
}

///////////////////////////////////////////////////////////////////////////////
// ModbusTask_ClearArm()

static void ModbusTask_ClearArm(const ModbusActions *observed)
{
    portENTER_CRITICAL(&mailbox_lock);
    if (actions.arm_epoch == observed->arm_epoch && actions.arm_us == observed->arm_us)
        actions.arm = false;
    portEXIT_CRITICAL(&mailbox_lock);
}

///////////////////////////////////////////////////////////////////////////////
// ModbusTask_Cycle()

static void ModbusTask_Cycle(void)
{
    const int64_t started_us = esp_timer_get_time();
    const uint32_t gap = previous_service_us ? (uint32_t)(started_us - previous_service_us) : 0;
    previous_service_us = started_us;
    const uint32_t period = MODBUS_TASK_PERIOD_MS * 1000u;
    const uint32_t jitter = gap > period ? gap - period : period - gap;
    if (gap > max_service_gap_us)
        max_service_gap_us = gap;
    if (gap && jitter > max_jitter_us)
        max_jitter_us = jitter;
    if (!driver_initialized && started_us - last_init_attempt_us >= 1000000)
    {
        last_init_attempt_us = started_us;
        driver_initialized = V20Modbus_Init();
        V20Modbus_Disarm();
    }
    ModbusActions command;
    portENTER_CRITICAL(&mailbox_lock);
    command = actions;
    actions.disarm = actions.recheck = actions.fault_ack = false;
    portEXIT_CRITICAL(&mailbox_lock);
    MotorRequest request = {0};
    SafetySnapshot safety = {0};
    (void)xQueuePeek(motor_requests, &request, 0);
    (void)xQueuePeek(safety_status, &safety, 0);
    const bool safe = SafetyTime_Fresh(&safety, (uint32_t)(esp_timer_get_time() / 1000)) &&
                      safety.commissioned && safety.relay_ok && safety.outputs_ok &&
                      !safety.estop_pressed && (!safety.vfd_fault_available || !safety.vfd_fault) &&
                      (!safety.contactor_available || safety.contactor_ok) &&
                      SafetyIO_Fault() == FAULT_NONE;
    const bool stop = !safety.stop_ok || SafetyIO_StopPending();
    request.run = request.run && request.permissive && !request.coast && !stop;
    if (command.disarm || !safe || stop)
    {
        if (command.disarm || !inhibit_seen)
            V20Modbus_Disarm();
        ModbusTask_ClearArm(&command);
        command.arm = false;
    }
    if (command.recheck)
    {
        command_fault = execution_fault = false; /* Accepted physical RESET only. */
        V20Modbus_RequestRecheck();
    }
    if (command.fault_ack && safe && !stop)
        (void)V20Modbus_RequestFaultAck();
    if (command.arm)
    {
        const bool fresh = (TickType_t)(xTaskGetTickCount() - request.tick) <
                           pdMS_TO_TICKS(V20_MAX_REQUEST_AGE_MS);
        if (safe && request.run && request.epoch == command.arm_epoch && fresh && !command_fault &&
            !execution_fault)
        {
            if (!V20Modbus_Arm())
                command_fault = true;
            ModbusTask_ClearArm(&command);
        }
        else if (started_us - command.arm_us >= (int64_t)V20_MAX_REQUEST_AGE_MS * 1000 ||
                 request.epoch > command.arm_epoch)
        {
            command_fault = true;
            ModbusTask_ClearArm(&command);
        }
    }
    if (command_fault || execution_fault)
    {
        if (!inhibit_seen)
            V20Modbus_Disarm();
        request.run = false;
    }
    if (driver_initialized)
        V20Modbus_Service(&request, safe);
    V20Modbus_GetStatus(&owner_status);
    const bool start_confirmed = V20Modbus_StartConfirmed(command.start_us);
    const bool stop_confirmed = V20Modbus_StopConfirmed(command.stop_us, command.stop_hz);
    /* High-water scans are diagnostic work, not a 1 kHz scheduling requirement. */
    if (!last_stack_sample_us || started_us - last_stack_sample_us >= 1000000)
    {
        stack_free_bytes = uxTaskGetStackHighWaterMark(NULL);
        last_stack_sample_us = started_us;
    }
    const uint32_t execution_us = (uint32_t)(esp_timer_get_time() - started_us);
    if (execution_us > max_service_us)
        max_service_us = execution_us;
    if (execution_us >= V20_SERVICE_BUDGET_US)
    {
        if (!execution_fault)
            V20Modbus_Disarm();
        execution_fault = true;
        overruns++;
    }
    if (command_fault || execution_fault)
    {
        owner_status.run_locked = true;
        owner_status.communication_ok = owner_status.ok = owner_status.ready = false;
        owner_status.run_authorized = owner_status.write_verification_pending = false;
    }
    inhibit_seen = !safe || stop || command_fault || execution_fault;
    owner_status.modbus_timing_fault = execution_fault;
    owner_status.bus.task_service_us = execution_us;
    owner_status.bus.task_service_max_us = max_service_us;
    owner_status.bus.task_service_gap_us = gap;
    owner_status.bus.task_service_gap_max_us = max_service_gap_us;
    owner_status.bus.task_jitter_max_us = max_jitter_us;
    owner_status.bus.task_overruns = overruns;
    owner_status.bus.task_stack_free_bytes = stack_free_bytes;
    owner_status.bus.task_reset_generation = command.reset_generation;
    owner_status.bus.task_published_ms = (uint32_t)(esp_timer_get_time() / 1000);
    ModbusFeedback completed = {
        .initialized = driver_initialized,
        .published_us = esp_timer_get_time(),
        .can_arm = owner_status.ready && owner_status.communication_ok &&
                   !owner_status.run_locked && owner_status.drive_fault_free &&
                   owner_status.status_valid && !owner_status.run_authorized,
        .can_ack = V20_FAULT_ACK_VERIFIED && owner_status.status_valid &&
                   !owner_status.run_authorized &&
                   (owner_status.status & V20_STATUS_FAULT_BIT) != 0 &&
                   owner_status.reference_config_valid,
        .start_us = command.start_us,
        .stop_us = command.stop_us,
        .stop_hz = command.stop_hz,
        .start_confirmed = start_confirmed && !command_fault && !execution_fault,
        .stop_confirmed = stop_confirmed && !command_fault && !execution_fault};
    (void)xQueueOverwrite(motor_status, &owner_status);
    portENTER_CRITICAL(&mailbox_lock);
    feedback = completed;
    portEXIT_CRITICAL(&mailbox_lock);
}

///////////////////////////////////////////////////////////////////////////////
// ModbusTask()

void ModbusTask(void *argument)
{
    (void)argument;
    ESP_ERROR_CHECK(esp_task_wdt_add(NULL));
    /* Like the former Control_Init path, initial UART installation precedes
     * periodic execution accounting. Later retries remain inside its budget. */
    driver_initialized = V20Modbus_Init();
    V20Modbus_Disarm();
    last_init_attempt_us = esp_timer_get_time();
    TickType_t wake = xTaskGetTickCount();
    for (;;)
    {
        ESP_ERROR_CHECK(esp_task_wdt_reset());
        ModbusTask_Cycle();
        /* Skip elapsed slots after a stall. Never spin/replay missed transactions. */
        const TickType_t now = xTaskGetTickCount();
        if ((TickType_t)(now - wake) >= pdMS_TO_TICKS(MODBUS_TASK_PERIOD_MS))
            wake = now;
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(MODBUS_TASK_PERIOD_MS));
    }
}
