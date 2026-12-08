///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * ModbusTask.h
 *
 * Single-owner Modbus task and non-blocking ControlTask command mailbox.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// Include guard

#pragma once

///////////////////////////////////////////////////////////////////////////////
// System includes

#include <stdbool.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "TaskData.h"

///////////////////////////////////////////////////////////////////////////////
// Function declarations

/* Only ModbusTask calls the raw V20 driver. ControlTask alone submits these
 * mailbox actions; acceptance of ARM is never START confirmation. */
void ModbusTask(void *argument);
bool ModbusTask_IsReady(void);
void ModbusTask_GetStatus(MotorStatus *status);
bool ModbusTask_Arm(uint32_t epoch);
void ModbusTask_Disarm(void);
void ModbusTask_RequestRecheck(void);
bool ModbusTask_RequestFaultAck(void);
bool ModbusTask_StartConfirmed(int64_t entered_us);
bool ModbusTask_StopConfirmed(int64_t entered_us, float maximum_hz);
