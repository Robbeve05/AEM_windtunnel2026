///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * V20Modbus.h
 *
 * Non-blocking Siemens SINAMICS V20 Modbus RTU driver for ESP32-S3.
 * Motor control is serviced by ControlTask; no actuator task is required.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// Include guard

#pragma once

///////////////////////////////////////////////////////////////////////////////
// System includes

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "TaskData.h"

///////////////////////////////////////////////////////////////////////////////
// Public definitions

/* SINAMICS V20 USS/Modbus status word (ZSW, holding register 40110) bits.
 * Single definition shared by the driver, ModbusTask and ControlTask. */
#define V20_STATUS_READY_BIT 0x0001u
#define V20_STATUS_READY_TO_OPERATE_BIT 0x0002u
#define V20_STATUS_OPERATION_ENABLED_BIT 0x0004u
#define V20_STATUS_FAULT_BIT 0x0008u
#define V20_STATUS_OFF2_BIT 0x0010u
#define V20_STATUS_OFF3_BIT 0x0020u
#define V20_STATUS_INHIBIT_BIT 0x0040u
#define V20_STATUS_REMOTE_BIT 0x0200u

/* [counts] Main setpoint (HSW) and main actual value (HIW) scaling:
 * 16384 (0x4000) corresponds to 100 % of the V20 reference frequency. */
#define V20_HSW_FULL_SCALE 16384.0f

///////////////////////////////////////////////////////////////////////////////
// Public enumerations

typedef enum
{
    V20_COMM_NONE,
    V20_COMM_UART_INIT_FAILED,
    V20_COMM_UART_TX_FAILED,
    V20_COMM_UART_RX_FAILED,
    V20_COMM_TIMEOUT,
    V20_COMM_CRC_ERROR,
    V20_COMM_INVALID_FRAME,
    V20_COMM_MODBUS_EXCEPTION,
    V20_COMM_UNEXPECTED_REGISTER_VALUE,
    V20_COMM_STALE_RESPONSE
} V20CommError;

typedef enum
{
    V20_OP_NONE,
    V20_OP_READ_STATUS,
    V20_OP_READ_REFERENCE,
    V20_OP_READ_WATCHDOG,
    V20_OP_WRITE_CONTROL
} V20Operation;

/* Initialise UART once. Does not transmit a RUN command. */

///////////////////////////////////////////////////////////////////////////////
// Function declarations

bool V20Modbus_Init(void);

/*
 * Advance at most one part of an RTU transaction. ModbusTask is the sole owner;
 * ControlTask must use the ModbusTask mailbox API, never this UART context.
 * Does not wait for a Modbus response or delay the calling task.
 * safety_ok MUST come from validated physical safety/operational feedback.
 * The request comes from the existing one-element motor_requests queue.
 */
void V20Modbus_Service(const MotorRequest *request, bool safety_ok);

/* Snapshot for the existing one-element motor_status queue.
 * write_verification_pending is bounded uncertainty, never a write ACK or a
 * healthy communication claim. Only established RUNNING may tolerate it while
 * retaining every safety/process permissive. Recovery diagnostics retain the
 * original unconfirmed write separately from the fresh status transaction. */
void V20Modbus_GetStatus(MotorStatus *status);

/*
 * Call ONLY on an accepted NEW physical Start transition (READY->STARTING).
 * Returning true merely arms software; it is NOT a safety function.
 */
bool V20Modbus_Arm(void);

/* Inhibit future RUN telegrams and prioritise an OFF1 telegram. */
void V20Modbus_Disarm(void);

/*
 * Request a fresh STOP + read-only commissioning verification.
 * Call only after an explicit Reset and verified healthy safety input.
 * It never clears an actual VFD fault or arms the motor.
 */
void V20Modbus_RequestRecheck(void);

/* Physical RESET only. Additional verified configuration and live safety are
 * checked inside the driver. ON remains zero throughout the bounded pulse. */
bool V20Modbus_RequestFaultAck(void);
bool V20Modbus_StartConfirmed(int64_t start_entered_us);
/* Simulation-only fault/permission injection; real firmware always rejects. */
bool V20Modbus_Simulate(const char *name, bool active);

/* Standard Modbus RTU CRC16 (public to facilitate host-side tests). */
uint16_t V20Modbus_Crc16(const uint8_t *data, size_t length);
const char *V20Modbus_ErrorName(V20CommError error);
const char *V20Modbus_OperationName(V20Operation operation);

/* True only after OFF1 was acknowledged and a subsequent fresh speed report
 * confirms the drive below the threshold. No safety-rated standstill claim. */
bool V20Modbus_StopConfirmed(int64_t stop_entered_us, float maximum_hz);
