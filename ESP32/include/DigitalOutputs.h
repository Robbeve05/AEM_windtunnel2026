///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * DigitalOutputs.h
 *
 * Indicator-lamp outputs on the DO expander; not a safety function. DO1
 * (former VFD-enable relay 11K3) is removed from the hardware and is held
 * inactive as a spare.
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

#include "StatusIndicators.h"

///////////////////////////////////////////////////////////////////////////////
// Public data structures

typedef enum
{
    OUTPUT_EVENT_NONE,
    OUTPUT_I2C_FAILURE,
    OUTPUT_ACK_MISSING
} OutputEventReason;
typedef enum
{
    OUTPUT_OP_NONE,
    OUTPUT_OP_WRITE,
    OUTPUT_OP_DIRECTION
} OutputOperation;
typedef struct
{
    bool valid, ack_valid, last_written_valid;
    uint64_t timestamp_us;
    uint32_t sequence, duration_us;
    uint8_t address, requested_image, confirmed_image, last_written_image;
    int driver_error;
    unsigned bus_result;
    OutputEventReason reason;
    OutputOperation operation;
} OutputDiagnosticEvent;

typedef struct
{
    bool initialized, confirmed_valid;
    uint8_t requested_image, confirmed_image;
    uint32_t write_errors;
    uint64_t last_ack_us;
    bool last_written_valid;
    uint8_t last_written_image;
    OutputDiagnosticEvent last_event, last_unhealthy_event;
    bool write_ack_valid;
} DigitalOutputStatus;

///////////////////////////////////////////////////////////////////////////////
// Function declarations

/* Called once, before tasks, after the shared I2C bus is ready. */
bool DigitalOutputs_Init(void);
// InputHandlerTask owns output updates. Success acknowledges the image over
// I2C write ACK, not physical lamp feedback.
bool DigitalOutputs_Set(StatusIndicator indicators);

void DigitalOutputs_GetStatus(DigitalOutputStatus *status);
