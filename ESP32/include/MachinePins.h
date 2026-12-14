///////////////////////////////////////////////////////////////////////////////
// File information

/*
 * MachinePins.h
 *
 * Physical assignments only.
 *
 * Author: R.E. van Eekelen
 */

///////////////////////////////////////////////////////////////////////////////
// Include guard

#pragma once

// DIGITAL INPUTS - Waveshare DI1..DI8 map in order to GPIO4..GPIO11.

///////////////////////////////////////////////////////////////////////////////
// Public definitions

#define ESTOP_PRESSED_GPIO 4
#define RESET_BUTTON_GPIO 5
#define START_BUTTON_GPIO 6
#define STOP_BUTTON_OK_GPIO 7
#define SAFETY_RELAY_OK_GPIO 8
#define VFD_FAULT_DI_GPIO 9
#define CONTACTOR_FEEDBACK_GPIO 10
#define SPARE_DI_GPIO 11
#define BOARD_DI_PINS {4, 5, 6, 7, 8, 9, 10, 11}
// DI1..DI8 are one contiguous GPIO block; SafetyIO.c derives its input mask
// and raw_levels bit index from these two values and asserts contiguity.
#define BOARD_DI_FIRST_GPIO 4
#define BOARD_DI_COUNT 8
// DIGITAL OUTPUTS - zero-based expander bits, NOT ESP32 GPIOs
// DO1 is a spare: relay 11K3 (former VFD In1 Enable) is removed from the
// hardware (owner, 2026-12-14). Firmware holds DO1 inactive.
#define SPARE_DO1_BIT 0
// Installed lamp test: DO2 is green and DO3 is red; DO4 is yellow.
#define GREEN_INDICATOR_DO_BIT 1
#define RED_INDICATOR_DO_BIT 2
#define YELLOW_INDICATOR_DO_BIT 3
#define SPARE_DO5_BIT 4
#define SPARE_DO6_BIT 5
#define SPARE_DO7_BIT 6
#define SPARE_DO8_BIT 7
// MODBUS RTU
#define MODBUS_UART_PORT 1
#define MODBUS_TX_PIN 17
#define MODBUS_RX_PIN 18
#define MODBUS_DE_PIN 21
// I2C
#define SENSOR_I2C_SDA_PIN 42
#define SENSOR_I2C_SCL_PIN 41
// ETHERNET
#define ETH_MOSI_PIN 13
#define ETH_MISO_PIN 14
#define ETH_SCLK_PIN 15
#define ETH_CS_PIN 16
#define ETH_INT_PIN 12
#define ETH_RESET_PIN 39
// ONBOARD WS2812
#define BOARD_HEARTBEAT_LED_GPIO 38
