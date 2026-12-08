#pragma once
#include "MachinePins.h"
/* Physical I/O values copied from the installed project's configuration.
 * These are NOT new commissioning approvals or verified wiring measurements. */
#define SIMULATION_MODE 0
#define SAFETY_IO_COMMISSIONED 1
#define SAFETY_RELAY_OK_ACTIVE_LEVEL 0
#define ESTOP_PRESSED_ACTIVE_LEVEL 1
#define STOP_BUTTON_OK_ACTIVE_LEVEL 0
#define START_BUTTON_ACTIVE_LEVEL 0
#define RESET_BUTTON_ACTIVE_LEVEL 0
#define VFD_FAULT_DI_FITTED 0
#define CONTACTOR_FEEDBACK_FITTED 0
#define VFD_FAULT_DI_ACTIVE_LEVEL (-1)
#define CONTACTOR_OK_ACTIVE_LEVEL (-1)
#define BOARD_DO_ACTIVE_LEVEL 0
#define VFD_ENABLE_ACTIVE_LEVEL 0
#define EXTERNAL_STATUS_LEDS_ENABLED 1
#define BOARD_DO_I2C_ADDRESS 0x20
#define SENSOR_I2C_HZ 400000
#define I2C_TIMEOUT_MS 10
#define I2C_SENSOR_TIMEOUT_MS 2
#define BUTTON_DEBOUNCE_MS 30u
#define INPUT_TIMEOUT_MS 100u
#define STATUS_LED_BLINK_PERIOD_MS 1000u
#define TEST_BAUD 38400
#define TEST_SLAVE 1
#define TEST_RESPONSE_MS 80u
#define TEST_QUARANTINE_MS 160u
#define TEST_DRIVE_WATCHDOG_MS 500u
#define TEST_STATUS_STALE_MS 600u
#define TEST_START_TIMEOUT_MS 5000u
#define TEST_PREPARE_TIMEOUT_MS 5000u
#define TEST_STOP_TIMEOUT_MS 30000u
#define TEST_FAULT_ACK_VERIFIED 1

/* Unused sensor-address labels required by the copied diagnostics formatter. */
#define PITOT_ADDRESS 0x28
#define BOARD_RTC_I2C_ADDRESS 0x51
#define PRESSURE_TAPS_ENABLED 0
