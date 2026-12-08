///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * TaskData.h
 *
 * Task entry points. Message types are in TaskMessages.h; queue and event
 * handles are in TaskQueues.h and are included only where they are used.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// Include guard

#pragma once

///////////////////////////////////////////////////////////////////////////////
// Application includes

#include "TaskMessages.h"

///////////////////////////////////////////////////////////////////////////////
// Function declarations

void InputHandlerTask(void *argument);
void ControlTask(void *argument);
void SensorTask(void *argument);
void PiCommunicationTask(void *argument);
