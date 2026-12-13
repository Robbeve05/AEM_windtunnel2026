# Siemens SINAMICS V20 — Modbus RTU

Technical integration reference for Siemens V20 `6SL3210-5BE25-5UV1` and the industrial ESP32-S3 controller. **This describes the software interface, not a commissioned installation.** Verify all drive settings against the physical V20, its current manual and the actual motor nameplate.

## Transport and wiring

- Built-in isolated RS-485 interface; ESP32 internal UART connections are TX GPIO17, RX GPIO18 and RTS GPIO21. Use the board's isolated A+/B- terminals, not raw ESP32 pins.
- Modbus **RTU** (not Modbus TCP), configured in the application for **115200 baud, 8E1, slave 1**. Verify the drive's actual P2010 encoding before using this baud rate.
- Check A/B polarity, reference connection, termination, shielding and the drive's documented terminals.
- The electrical emergency stop must remain independent of Modbus, the ESP32 and its software. OFF1 is an operational stop, **not** a safety-rated stop.

## Drive parameter checklist

| Parameter | Intended setup / verification |
| --- | --- |
| P0700 | 5 — command source USS/Modbus |
| P1000 | 5 — frequency setpoint USS/Modbus |
| P2023 | 2 — Modbus; perform required power cycle |
| P2021 | 1 — slave address |
| P2022 | 20 ms drive response processing; firmware receive timeout is configured separately |
| P2010[0] | Set per Siemens coding for **115200 baud**; verify on the real V20 |
| P2034 / P2035 | 2 / 1 — even parity and one stop bit (8E1) |
| P2000 | 50 Hz reference frequency |
| P2014[0] | 500 ms telegram watchdog; verify on drive and test physical communication loss |

Motor data, allowable frequency range, direction and drive acceleration/deceleration parameters P1120/P1121 need independent verification. Do not infer motor rated shaft power from the V20's 5.5 kW system rating.

## Modbus register contract

| Function | Holding register | PDU address | Meaning |
| --- | --- | --- | --- |
| STW | 40100 | 99 | Command word: 0x047E OFF1; 0x047F forward/run |
| HSW | 40101 | 100 | Setpoint 0–16384 for 0–100% of P2000 |
| ZSW / HIW | 40110 / 40111 | 109 / 110 | Status word and actual-frequency indication |
| Watchdog | 40001 | 0 | Readback only; not assumed identical to P2014 |
| Reference | 40016 | 15 | 5000 = 50.00 Hz |

The driver uses FC16 for combined STW/HSW writes and FC03 for reads. It does not configure the watchdog or automatically change V20 parameters. Modbus registers are big-endian with low-byte-first CRC transmission. Driver initialization bootstraps with status/reference/watchdog reads and then requests OFF1 when V20 writes are permitted. STOPPED_PREPARE verifies a post-reset stopped command and fresh stopped feedback before READY; STARTING waits for post-START operation-enabled feedback. A 0 Hz setpoint does not replace an explicit OFF1 stop.

Requests have bounded response handling, including frame timing and late-response quarantine. A write timeout does **not** prove that the V20 ignored a RUN command. The controller therefore avoids blind automatic RUN retries and attempts a stop following communication errors. The drive's independent telegram-watchdog response must be tested in hardware.

## Current controller architecture

The ESP32 uses an internal GPTimer and a **100 Hz / 10 ms** control cycle. A dedicated ModbusTask owns UART service at a nominal 1 ms cadence; responses are not expected to complete inside each 10 ms control period. ControlTask uses a latest-value mailbox. See [the scheduling investigation](../../ESP32/README.md#independent-modbus-scheduling-and-timing-investigation-2026-12-01) for priorities, measurements and the opt-in 40 ms write evaluation.

- **MANUAL:** frequency setpoint through a separate fifth-order ramp.
- **AUTO:** selectable identified frequency PI (current selection) or torque PID/inverse model. Both share physical START and safety handling.
- Frequency permissions are enabled for the requested motor-disconnected bench configuration; numeric identification and valid calibration are still checked. Torque-to-V20 remains disabled.
- None of these settings prove physical commissioning.

See [ESP32 README](../../ESP32/README.md) and [Torque control](../control/TORQUE-CONTROL.md). The current software state and commissioning flags, not historical tuning figures, determine whether the machine can be operated.

## Build and validation

From `ESP32/`:

```bash
pio run -e waveshare_s3
```

Windows host regression tests: `archive/tests/ESP32/run_host_tests.ps1`.

The host tests use hardware mocks. Physical commissioning must additionally verify the V20 parameter values, feedback scaling, initial OFF1 behavior, frequency tracking, fault handling, connection-loss watchdog, K2 operational enable, independent emergency stop and fan coast-down.

## Sources

- [Siemens V20 Operating Instructions (12/2024)](https://support.industry.siemens.com/cs/attachments/109977897/V20_op_instr_1224_en-US.pdf)
- [Siemens V20 Operating Instructions (03/2021)](https://support.industry.siemens.com/cs/attachments/109799545/V20_op_instr_0321_en-US.pdf)

Parameter/register interpretations must be confirmed for the firmware revision and actual installed drive before commissioning.
