///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * TaskQueues.h
 *
 * Inter-task queues and the STOP request event group. All are statically
 * allocated and created once by TaskQueues_Create() before any task starts.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// Include guard

#pragma once

///////////////////////////////////////////////////////////////////////////////
// System includes

#include <stdbool.h>

///////////////////////////////////////////////////////////////////////////////
// FreeRTOS includes

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "TaskMessages.h"

///////////////////////////////////////////////////////////////////////////////
// Public definitions

// [items, fixed] Latest-value queues hold one element: producers use
// xQueueOverwrite and consumers xQueuePeek or xQueueReceive.
#define TASK_QUEUE_LATEST_VALUE_LENGTH 1u

// [items, fixed] Pi command FIFO depth; a full FIFO rejects new commands.
#define TASK_QUEUE_COMMANDS_LENGTH 16u

// [event bit] Controlled STOP request (Ethernet loss, remote STOP command).
// ControlTask treats it exactly like the physical STOP button.
#define STOP_REQUEST BIT0

///////////////////////////////////////////////////////////////////////////////
// Public declarations

extern QueueHandle_t commands;       /* PiCommand FIFO, PiCommunication -> Control. */
extern QueueHandle_t pitot_samples;  /* PitotSample, latest value, Control. */
extern QueueHandle_t pressure_taps;  /* PressureTapSample, latest value, Sensor. */
extern QueueHandle_t motor_requests; /* MotorRequest, latest value, Control -> Modbus. */
extern QueueHandle_t motor_status;   /* MotorStatus, latest value, Modbus -> Control. */
extern QueueHandle_t telemetry;      /* Telemetry, latest value, Control -> readers. */
extern QueueHandle_t safety_status;  /* SafetySnapshot, latest value, InputHandler. */
extern QueueHandle_t pi_heartbeat;   /* PiHeartbeat, latest value, PiCommunication. */
extern EventGroupHandle_t events;    /* STOP_REQUEST. */

///////////////////////////////////////////////////////////////////////////////
// Function declarations

/* Creates every queue and the event group from static storage. Called once
 * from StartApplicationTasks() before the first task is created. */
void TaskQueues_Create(void);

/* True when every queue and the event group exists. */
bool TaskQueues_Verify(void);
