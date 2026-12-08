#pragma once
/* User selected PicoScope triggering on the measured RS485 signals instead.
 * No physical GPIO is assigned without a verified board schematic. */
#ifndef MB_DIAG_TRIGGER_ENABLE
#define MB_DIAG_TRIGGER_ENABLE 0
#endif
#ifndef MB_DIAG_TRIGGER_GPIO
#define MB_DIAG_TRIGGER_GPIO (-1)
#endif
#ifndef MB_DIAG_TRIGGER_BOARD_VERIFIED
#define MB_DIAG_TRIGGER_BOARD_VERIFIED 0
#endif
#if MB_DIAG_TRIGGER_ENABLE && (!MB_DIAG_TRIGGER_BOARD_VERIFIED || MB_DIAG_TRIGGER_GPIO < 0)
#error "Confirm a free pin against the board schematic before enabling the trigger"
#endif

#if MB_DIAG_TRIGGER_ENABLE && (MB_DIAG_TRIGGER_GPIO != 1 && MB_DIAG_TRIGGER_GPIO != 43 && MB_DIAG_TRIGGER_GPIO != 44)
#error "Pin conflicts with onboard peripherals, safety inputs, USB, flash/PSRAM, or is not a candidate output"
#endif
