///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * PiProtocol.h
 *
 * Raspberry Pi command protocol types and parser declaration.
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
// Public enumerations

typedef enum
{
    MODE_AUTO = 0,
    MODE_MANUAL
} OperatingMode;
typedef enum
{
    CMD_STOP,
    CMD_START,
    CMD_SETPOINT,
    CMD_PID,
    CMD_PING,
    CMD_FILTER,
    CMD_MODE,
    CMD_FREQ
} CommandType;

///////////////////////////////////////////////////////////////////////////////
// Public data structures

typedef struct
{
    CommandType type;
    float values[3];
} PiCommand;

///////////////////////////////////////////////////////////////////////////////
// Function declarations

bool PiProtocol_Parse(const char *line, PiCommand *command);

/* State gate for remote commands. drive_active is true in STARTING, RUNNING
 * and STOP. MODE and FILTER need an inactive drive; FREQ needs MANUAL mode. */
bool PiProtocol_StateAllowsCommand(CommandType type, bool drive_active, OperatingMode mode);
