///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * TaskQueues.c
 *
 * Static storage and creation of the inter-task queues and event group.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// System includes

#include "esp_err.h"
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// FreeRTOS includes

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "TaskQueues.h"

///////////////////////////////////////////////////////////////////////////////
// Local definitions

#define LATEST TASK_QUEUE_LATEST_VALUE_LENGTH

///////////////////////////////////////////////////////////////////////////////
// File-local variables

QueueHandle_t commands, pitot_samples, pressure_taps, motor_requests, motor_status, telemetry,
    safety_status, pi_heartbeat;
EventGroupHandle_t events;

static StaticQueue_t commands_queue, pitot_samples_queue, pressure_taps_queue, motor_requests_queue,
    motor_status_queue, telemetry_queue, safety_status_queue, pi_heartbeat_queue;
static StaticEventGroup_t events_group;

static uint8_t commands_storage[TASK_QUEUE_COMMANDS_LENGTH * sizeof(PiCommand)];
static uint8_t pitot_samples_storage[LATEST * sizeof(PitotSample)];
static uint8_t pressure_taps_storage[LATEST * sizeof(PressureTapSample)];
static uint8_t motor_requests_storage[LATEST * sizeof(MotorRequest)];
static uint8_t motor_status_storage[LATEST * sizeof(MotorStatus)];
static uint8_t telemetry_storage[LATEST * sizeof(Telemetry)];
static uint8_t safety_status_storage[LATEST * sizeof(SafetySnapshot)];
static uint8_t pi_heartbeat_storage[LATEST * sizeof(PiHeartbeat)];

///////////////////////////////////////////////////////////////////////////////
// Initialization

///////////////////////////////////////////////////////////////////////////////
// TaskQueues_Create()

void TaskQueues_Create(void)
{
    safety_status = xQueueCreateStatic(LATEST, sizeof(SafetySnapshot), safety_status_storage,
                                       &safety_status_queue);
    pi_heartbeat =
        xQueueCreateStatic(LATEST, sizeof(PiHeartbeat), pi_heartbeat_storage, &pi_heartbeat_queue);
    commands = xQueueCreateStatic(TASK_QUEUE_COMMANDS_LENGTH, sizeof(PiCommand), commands_storage,
                                  &commands_queue);
    pitot_samples = xQueueCreateStatic(LATEST, sizeof(PitotSample), pitot_samples_storage,
                                       &pitot_samples_queue);
    pressure_taps = xQueueCreateStatic(LATEST, sizeof(PressureTapSample), pressure_taps_storage,
                                       &pressure_taps_queue);
    motor_requests = xQueueCreateStatic(LATEST, sizeof(MotorRequest), motor_requests_storage,
                                        &motor_requests_queue);
    motor_status =
        xQueueCreateStatic(LATEST, sizeof(MotorStatus), motor_status_storage, &motor_status_queue);
    telemetry = xQueueCreateStatic(LATEST, sizeof(Telemetry), telemetry_storage, &telemetry_queue);
    events = xEventGroupCreateStatic(&events_group);
    ESP_ERROR_CHECK(TaskQueues_Verify() ? ESP_OK : ESP_ERR_INVALID_STATE);
}

///////////////////////////////////////////////////////////////////////////////
// Module-specific functionality

///////////////////////////////////////////////////////////////////////////////
// TaskQueues_Verify()

bool TaskQueues_Verify(void)
{
    return commands && pitot_samples && pressure_taps && motor_requests && motor_status &&
           telemetry && safety_status && pi_heartbeat && events;
}
