# Windtunnel — ESP32-S3 controller

Firmware for the Avans Aerospace wind tunnel, maintained on the **`main` branch** of [AEM_windtunnel2026](https://github.com/Robbeve05/AEM_windtunnel2026). The ESP32 controls the installation; the Raspberry Pi/Windows native PySide6 HMI is the operator interface (see [HMI/README.md](../HMI/README.md)).

> **Commissioning warning:** A successful build, simulation or HMI connection does not make the installation safe to operate. The independent hardwired emergency-stop/safety circuit must work without the ESP32. The operator has requested a bench release with the motor disconnected: safety I/O, V20 command and frequency-model permission flags are enabled, while torque AUTO is disabled. This is not installation validation; physical interlocks and deliberate RESET/START remain mandatory. See the current implementation matrix in [the V20 audit](../docs/V20_STARTUP_AUDIT.md#16-implementation-and-validation-update).

## Architecture

- **Hardware:** Waveshare industrial ESP32-S3-PoE-ETH-8DI-8DO; Ethernet TCP to the Pi, RS-485 Modbus RTU to Siemens SINAMICS V20, I2C to Pitot/pressure-sensor hardware, industrial DI for buttons and safety feedback, DO for indicator lamps.
- **RTOS:** FreeRTOS with an internal GPTimer, **100 Hz (10 ms)** control cycles. Timer alarms alternate sensor and control notifications at **5 ms** phases. ControlTask samples the Pitot sensor at 100 Hz and applies a rolling five-sample average (`PITOT_AVERAGE_SAMPLES`) updated every 10 ms; telemetry is sent every 20 ms (50 Hz, `TELEMETRY_PERIOD_MS`). ModbusTask exclusively services UART every nominal 1 ms; responses need not complete within one 10 ms control period. The FreeRTOS tick is already configured at 1000 Hz.
- **Timing faults:** `CONTROL_CLOCK_MISSED_TICKS_ALLOWED` defaults to `1`, tolerating one consecutive missed 100 Hz clock tick. Set it to `0` for strict clock-miss handling. A 50 ms clock timeout, control execution at or above 10 ms, or Modbus service at or above 5 ms still faults immediately; the tolerance does not relax those limits.
- **DO1 / relay 11K3 removed (owner decision 2026-12-14):** the V20 In1/OFF2 enable relay is no longer fitted, so firmware no longer drives or acknowledges DO1 (`SPARE_DO1_BIT`, held inactive). The V20 is commanded over Modbus only; the start sequence still waits for the V20 to acknowledge the RUN control word. The DO expander drives indicator lamps only: after the first successful output initialization, an unacknowledged lamp write (I2C NACK/bus busy) never raises fault 0303 or blocks READY/START/RUN; it is logged as `Output ACK missing (indicator lamps)` and kept in the output diagnostics. The former switch `OUTPUT_ACK_INTERLOCK_ENABLED` was removed.
- **Startup:** hardware and NVS-backed fan calibration are initialized before application tasks, then queues/event groups and tasks are created. Flash initialization must not overlap the 10 ms control task. The control loop waits for required task-ready bits; those bits indicate local initialization, not live sensor, V20 or Pi health. Failed initialization leaves motor outputs inhibited.
- **Control modes:** MANUAL commands V20 frequency in Hz through a fifth-order ramp; AUTO uses an airspeed reference ramp and one generic ISA/Tustin regulator with a selectable torque or identified frequency plant to produce V20 Hz. A valid stored fan calibration can supply the base frequency.
- **Operational state machine:** eight states, `INIT → WAIT → STOPPED_PREPARE → READY → STARTING → RUNNING → STOP → READY`, with latched FAULT branches (transitions are governed by interlocks and commands). The controller publishes state, input and drive diagnostics to the HMI.

The serial console reports startup readiness and task states every five seconds. On a new fault, it also logs the state the controller faulted from, the latched reason, and the safety, sensor, and V20 readiness/communication flags from that fault cycle. Its diagnostics distinguish local task initialization from current hardware health: sensor samples may remain invalid or stale, the V20 may not respond, and the Pi heartbeat may be absent even after the corresponding task/listener initialized. Ethernet link/IP, each raw DI1-DI8 level, interpreted input function and configured polarity, commissioning flags, machine state/fault, output image and status indication are included. The onboard RGB LED adds a brief blue pulse each second while fresh control-cycle notifications are being processed; the existing red/amber/green colors continue to show machine status. External lamps follow the same state indication: DO2 green, DO3 red, DO4 yellow/amber. Output-image acknowledgement is not physical contact feedback. These reports do not issue output or motor commands.

### Main firmware files

| File | Responsibility |
| --- | --- |
| `src/main.c` | Calls `StartApplicationTasks()` |
| `src/ApplicationTasks.c` | Creates hardware services, event groups and FreeRTOS tasks |
| `src/TaskQueues.c` | Statically allocated inter-task queues and the STOP_REQUEST event group (`TaskQueues.h`); message types in `TaskMessages.h` |
| `src/InputHandlerTask.c` | Reads/validates buttons, writes indicator-lamp outputs |
| `src/SafetyIO.c` | Reads safety-related DI, interrupt latches, fault/stop signals and simulated inputs |
| `src/SensorTask.c` | Acquires and publishes the pressure-tap samples (ControlTask acquires the Pitot) |
| `src/ModbusTask.c` | Sole UART owner, latest-value request/command mailbox, 1 ms service and timing instrumentation |
| `src/ControlTask.c` | State machine coordination, references, selected plant, generic controller, drive requests and diagnostics |
| `src/PiCommunicationTask.c` | Ethernet TCP text commands, heartbeats and status telemetry |
| `src/PidController.c` | Generic ISA/Tustin NONE/P/PI/PID and integrator management |
| `src/TorqueModel.c` | One-mass design, torque feedforward and inverse slip model |
| `src/FrequencyModel.c` | Gain schedule (local FOPDT/SIMC models), frequency feedforward, bumpless scheduled PI step and actuator decisions |
| `src/FanCalibration.c` | Stores and retrieves the fan characteristic and gain-schedule models (NVS format 2) with commissioning record |
| `include/AppConfig.h` | Operating limits, timing, model parameters and commissioning flags |

Other drivers and public headers are organized under `src/` and `include/`; host tests are in `../archive/tests/ESP32/`. For module-specific detail see [Torque control](../docs/control/TORQUE-CONTROL.md), [V20 Modbus](../docs/hardware/V20_MODBUS.md), [Machine IO](../docs/hardware/MACHINE-IO.md), and [OTA setup](../docs/deployment/OTA-SETUP.md). Historical migration notes were removed because they contain superseded IO assignments.

### FreeRTOS tasks

| Task | Core | Priority | Stack (bytes, ESP-IDF) |
| --- | ---: | ---: | ---: |
| InputHandlerTask | 0 | 5 | 3072 |
| SensorTask | 0 | 3 | 4096 |
| ModbusTask | 1 | 6 | 4096 |
| ControlTask | 1 | 4 | 6144 |
| PiCommunicationTask | 0 | 2 | 8192 |
| HeartbeatTask | 0 | 1 | 3072 |
| OtaUpdateTask | 0 | 1 | 8192 |
| OtaMarkValidTask | 0 | 1 | 3072 |
| FaultDiagnosticsTask | 0 | 1 | 4096 |

The five-second stack monitor in `src/main.c` covers the tasks with a stored handle except ModbusTask (its handle is file-local in `ApplicationTasks.c`) and the two OTA tasks (created without a handle). ModbusTask publishes its own stack high-water mark in its diagnostics.

Velocity fields on the wire keep their legacy names: `airspeed_ms` and the other `*_ms` speed fields in TCP telemetry, JSON and CSV are metres per second, not milliseconds. Internal code uses `_mps` for velocities (CODING_STANDARD.md section 5); wire names change only together with a protocol version (SOFTWARE_REVIEW.md decision D-4).

Fault transitions default to one compact serial line. The read-only console
commands `FAULT?`, `FAULT HISTORY`, and `FAULT DETAIL` retrieve the latched cause,
32-event history, and captured full evidence. The old verbose status/WAIT dumps are removed. Stack and heap checks continue
every five seconds; healthy operation is quiet after the initial stack report,
with warnings for new or significantly worsening low stack space. Codes and the generated HMI dictionary are documented in
[FAULT_CODES.md](../docs/FAULT_CODES.md). See the
[interlock timestamp audit](../docs/INTERLOCK_TIMESTAMP_AUDIT.md) for the
cross-core freshness correction and validation limits.

## Physical inputs and safety

**Intended wiring from the electrical schematic dated 30 October 2026** (verify signal levels and terminals before commissioning):

| Waveshare terminal / GPIO | Schematic function |
| --- | --- |
| DI1 / GPIO4 | Emergency stop indication |
| DI2 / GPIO5 | Reset |
| DI3 / GPIO6 | Start |
| DI4 / GPIO7 | Stop |
| DI5 / GPIO8 | Safety feedback |

The Waveshare board documentation maps DI1-DI8 in order to GPIO4-GPIO11. The schematic's DI order is reflected in `MachinePins.h`. Current polarity settings reflect the reported observation that 24 V at DI corresponds to GPIO low: E-stop pressed, GPIO high; Reset/Start pressed, GPIO low; Stop and safety feedback healthy, GPIO low. These settings are provisional until individually verified through physical commissioning; `SAFETY_IO_COMMISSIONED=1` is the requested motor-disconnected bench setting, not a measured validation record. DI6 and DI7 are not assigned in the schematic and their optional VFD-fault/contactor features remain disabled. Emergency stop and safety faults must latch; Stop requests controlled deceleration where the drive remains healthy. After an E-stop is released, physical RESET acknowledges the latch and returns the state machine to WAIT only; READY remains blocked until all commissioning, sensor, drive and other permissive checks pass. Reset does not automatically restart the machine. Physical START/RESET are required, not remote actions.

On schematic sheet 11, DO1 drove relay 11K3, whose contact supplied the VFD In1 Enable signal shown on sheet 3. Relay 11K3 has been removed from the hardware (2026-12-14); DO1 is now a spare held inactive. DO2 and DO3 connect to indicators 10SH5 and 10SH6. Based on the operator's lamp test, firmware maps DO2 to green, DO3 to red, and DO4 to yellow/amber. Waveshare specifies opto-isolated Darlington outputs with up to 500 mA sink current. Thus DOx is a current-sinking output, not a +24 V source; the actual current path must be compatible with the field device and the board's COM/DGND connections. The monitor reported an acknowledged image of `0x00` while the DO indicators and stack lights were illuminated, so firmware now treats expander logic low as active and initializes the bank to inactive logic high. Verify indicator behavior with the motor/VFD isolated; software image acknowledgement is not physical output/contact feedback.

**The ESP32 ISR and the Modbus OFF1/OFF2 commands are not safety-rated functions.** The independent electrical safety circuit must remove hazardous actuation regardless of MCU execution, Ethernet, RTOS or Modbus. In particular, do not mistake an OFF1 controlled stop for a safety-rated emergency stop.

## Compile-time feedback-controller selection

Set `CONTROLLER_SETTING` in `include/AppConfig.h`:

```c
#define CONTROLLER_SETTING CONTROLLER_PI
```

| Value | AUTO torque feedback | Feedforward |
| --- | --- | --- |
| `CONTROLLER_NONE` | No P, I or D | Acceleration and fan-load model remain active |
| `CONTROLLER_P` | Proportional only | Active |
| `CONTROLLER_PI` | Proportional and integral (default) | Active |
| `CONTROLLER_PID` | Proportional, integral and filtered derivative | Active |

Selection is enforced in `PidController_Step()` through the ISA mode selected at initialization, so commands that update stored PID gains cannot activate disabled terms. It does **not** affect MANUAL frequency control and **does not** bypass physical AUTO commissioning gates. `NONE` means no feedback correction, not a stopped fan or disabled feedforward. Rebuild/flash firmware after changing the setting. These modes have not been physically tuned or commissioned.

## Control and calibration

**MANUAL:** enter a requested frequency from 0 to 50 Hz. The output follows a separate fifth-order frequency profile with slew, acceleration and jerk limits. MANUAL does not close the airspeed feedback loop.

**AUTO:** select `CONTROL_TYPE=CONTROL_FREQUENCY_PI` (current default) or `CONTROL_TORQUE_PI`. Both use `PidController.c` and the same filtered measurement. Torque adds inertia/load feedforward and an inverse slip model; frequency adds the stored calibration feedforward to an ISA PI frequency correction. Frequency permission flags are enabled by operator request; numeric identification defaults (gain and time constant) remain zero and valid stored fan calibration is still required. No model values are invented; AUTO start reports CONFIGURATION if these prerequisites are missing. See [controller equations and units](../docs/control/TORQUE-CONTROL.md). The frequency command is bounded; motor and drive dynamics still require physical verification.

For RUCK EL 710 D4 02, article 146531, the confirmed rotating inertias used in the theoretical one-mass model are:

- Motor: `J_MOTOR_KGM2 = 0.0182 kg·m²`
- Impeller: `J_FAN_KGM2 = 0.3530 kg·m²`
- Total: `J_TOTAL_KGM2 = 0.3712 kg·m²`

The motor nameplate, slip gain, fan load coefficient, airflow dynamics and frequency-to-torque behavior are **not yet fully validated**. Accordingly, physical AUTO remains blocked by `MOTOR_MODEL_TORQUE_TO_V20_ENABLED=0`; `SAFETY_IO_COMMISSIONED=1` and `V20_RUN_COMMISSIONED=1` are the requested bench settings. Check the actual values in the build before testing.

**Fan calibration:** the HMI guides a MANUAL-mode frequency sweep using the physical controls, stability checks and averaged Pitot readings. A characteristic can then be deployed to the ESP32, checked by version/CRC and retained in NVS. `cal_valid` indicates an accepted stored curve; the currently transmitted `cal_active` also reports `cal.valid` (curve available/used by AUTO), **not** whether a calibration session is running. The HMI calibration workflow has its own execution state. `CAL_INFO` uses the same convention.

The planned 16-channel ABP2 pressure-tap acquisition remains gated pending verified PCB hardware, sensor addresses and calibration. The I2C address clash between the upstream Pitot and default ABP2 configuration must be resolved; a mux selection alone does not isolate the upstream device.

## HMI, communication and diagnostics

The native [PySide6 HMI](../HMI/README.md) operates on Raspberry Pi or Windows with a local FastAPI backend. Its pages are Overview, Raw Data, Cp Analysis, Measurements, Storage and Settings (General/Calibration). The browser-based operator UI has been removed.

The dedicated Pi link uses static IPv4: ESP32 `192.168.50.2/24`, Raspberry Pi `192.168.50.1/24`, with no gateway or DHCP. The ESP32 TCP listener binds `0.0.0.0:5000`; the Pi initiates the connection. The line-oriented command protocol refreshes the application heartbeat only when a valid `PING` is received. Telemetry includes `ethernet_link`, `ipv4_configured`, `pi_tcp_connected`, `pi_heartbeat_received`, and `pi_heartbeat_fresh`; the legacy `pi_connected` field continues to mean heartbeat-dependent controller health. A TCP socket or configured IP alone is not an application-level online indication. The HMI should require a live TCP session and fresh heartbeat/status before reporting the controller online. The ESP32 reports, among other fields, machine state and fault, individual input conditions, Pitot measurement and age, V20 frequency/faults, calibration metadata, controller timing/jitter, missed deadlines, Modbus errors and connection state. In WAIT, `diag_blockers` is a bitmask from the same safety/process/reset predicates used by the WAIT-to-READY transition; the `diag_*` fields expose current signal values, including the raw V20 status word and the separate software RUN commissioning gate. These fields are read-only and do not change transitions or issue RUN/START/RESET commands. The Pi can request mode, setpoint, frequency, filter and calibration operations when allowed; physical safety and start/reset interlocks remain authoritative. `MODE` and `FILTER` are refused with `ERR MODE_OR_STATE` while the state is STARTING, RUNNING or STOP, and `FREQ` outside MANUAL mode. `STOP` is accepted in every state, replies `OK STOP_REQUESTED`, and takes the same controlled-stop path as the physical STOP button; it is not an emergency stop. Connection loss requests a stop and clears pending commands.

## Build and tests

From `ESP32/`, in a local directory without spaces:

```bash
pio run
```

Windows host regression tests:

```powershell
../archive/tests/ESP32/run_host_tests.ps1
python ../archive/tests/ESP32/test_source_layout.py -v
```

These tests use mocked hardware; they include V20 asynchronous responses, OFF1/stop confirmation, faults and recovery. A passing test suite cannot validate relay wiring, GPIO voltage levels, drive configuration, braking/coast behavior or functional safety.

## Commissioning checklist

1. Verify electrical drawings against physical NC/NO switches, terminal numbers, DI mapping, optocoupler polarity and an independent hardwired safety circuit.
2. With the motor independently inhibited, confirm boot and startup barrier, default-safe outputs, DI transitions, physical Start/Stop/Reset and FAULT/reset behavior.
3. Verify Pitot calibration, valid/stale sensor detection, networking and loss-of-communication response.
4. Configure and verify the Siemens V20 registers, motor nameplate parameters, Modbus status/frequency scaling, watchdog and OFF1 behavior.
5. Perform controlled MANUAL tests at low frequency, confirming Modbus RUN/OFF1 handling, ramp profiles, current, direction, fan coast-down and safe stopping.
6. Collect frequency-versus-airspeed data, validate the stored calibration and motor/fan dynamics, then evaluate AUTO in simulation and separate guarded physical tests before changing commissioning flags.
7. Commission the ABP2 pressure-tap channels and Cp measurement plumbing only after their hardware and calibration are verified.

**Do not treat this README as electrical approval or a safety assessment.** Physical commissioning requires qualified personnel and documented verification of the installed hardware.

See [Pitot feedback in MANUAL and AUTO](../docs/MANUAL-PITOT.md) for the operating policy and limitations.


### Unconfirmed RUN heartbeat read-back

A missing FC16 acknowledgement remains a timeout. Only a previously acknowledged,
identical STW/HSW RUN heartbeat with independently observed operation-enabled status
may enter bounded verification. START, changed HSW, STOP, invalid/stale demands,
unsafe status and exhausted watchdog budgets retain fail-safe handling. A second
ambiguous write requires a new positive write acknowledgement first.

Verification quarantines late bytes and sends one FC03 status/actual-frequency
read, without another RUN telegram. It requires fresh ready/remote/operation-enabled
feedback, inactive OFF2/OFF3, no inhibit/fault and actual frequency within 0 to 50 Hz.
STOP, E-stop, loss of permissive, epoch/setpoint changes or stale status cancel it.
The existing relay safety chain, startup fault 0704, physical RESET and separate
START requirements remain enforced.

The watchdog budget starts at the last **acknowledged** process-data request's
enqueue timestamp, never the ambiguous write or a successful read. It reserves
quarantine, the read response window, 8E1 wire times, RTU silence, 30 ms scheduling/
next-write allowance and 20 ms below configured P2014 (500 ms). It is checked at
entry, throughout quarantine and the read, and on completion. Late noise can
consume this budget and force a fault. The response timeout itself retains its
existing conservative enqueue origin; no blocking TX-completion wait was added.

`MotorStatus.write_verification_pending` explicitly reports uncertainty while
`communication_ok` is false. Only established RUNNING tolerates this bounded
state, retaining all other safety/process checks. A successful read never updates
write acknowledgement history. `recovery.original_write` retains the timed-out
13-byte request and expected 8-byte response. Four `write_*` counters and a
low-priority `MODBUS_RECOVERY` record distinguish attempts, recoveries and failures.
UART overflow/buffer/parity/framing flags are retained cumulatively, including
errors outside a pending transaction. Hardware RTS half-duplex on GPIO21 and the
single-transaction scheduler are unchanged.

Physical acceptance still requires measured RS-485 TX/DE timing, dropped ACKs,
late-response quarantine, STOP/E-stop/relay behavior during verification, actual
P2014 behavior and RESET/START testing on the commissioned wind tunnel. Host tests
and compilation are not hardware validation.


### Independent Modbus scheduling and timing investigation (2026-12-01)

The active configuration already uses `CONFIG_FREERTOS_HZ=1000`, 240 MHz and
both CPU cores. The 100 Hz GPTimer control clock is independent of that tick.
Previously UART service occurred once per ControlTask cycle: an 80 ms deadline
falling just after a service call could be observed roughly 10 ms late. A
`max_service_gap_us` of 10653 and `deadline_late_us` of 10239 are consistent with
that polling quantization plus jitter; they do not prove why the drive omitted
an acknowledgement.

ModbusTask now runs on core 1 at priority 6, above ControlTask (4) and the
priority a core-0 InputHandler (5) could lend ControlTask through the I2C mutex.
Its 1 ms `vTaskDelayUntil` wait releases the CPU and skips missed slots without
replaying transactions. UART installation and its ISR remain on core 1.
ControlTask retains its 5 ms sensor/control phases and 100 Hz algorithm; it
performs no UART work and only reads coherent published snapshots. A mailbox
ARM is tied to the accepted physical START epoch and waits for that epoch's
fresh RUN request. STOP cancels queued arming. Confirmation is computed by the
UART owner using the existing acknowledged-write and subsequent-status rules.

`motor_requests` remains a one-element overwrite queue. There is no setpoint
FIFO or per-period write queue. The owner checks fresh safety snapshots and
non-consuming STOP/emergency latches before service. STOP takes the next serial
slot; it cannot safely overlap an in-flight response. Native injection of a
70 ms pending status reply measured 72 ms until OFF1 transmission. Hardware
emergency/relay inhibition continues independently of that protocol latency.
The existing 5 ms UART execution guard, 10 ms control guard, 50 ms control/demand
freshness bounds, 80 ms response timeout, quarantine and 500 ms V20 watchdog
settings remain enforced. A stalled owner's snapshot expires after the same
50 ms control-clock bound. Startup RESET 0704, physical RESET and separate START
remain required. An owner execution overrun uses the existing timing-fault latch.

Remaining waits were reviewed: ControlTask's Pitot I2C read has a 2 ms budget
plus tick granularity and a zero-wait ownership attempt. Core-0 InputHandler's
output writer uses a priority-inheriting mutex and 10 ms I2C operations;
network accept/receive/send and console formatting stay on core 0. IDF's TCP/IP
task has priority 18 with no fixed core, so it and interrupts/critical sections
can still cause jitter on core 1. No hard 1 ms latency guarantee is claimed.
No physical TX-completion blocking wait or serial output was added to either
time-critical task. The buffered UART queues at most one 13-byte request;
receive/event processing is bounded and non-blocking.

`write_deadline_misses` counts each RUN-history write whose enqueue-to-enqueue
interval exceeds `V20_COMMAND_PERIOD_MS * 1000` by more than
`V20_WRITE_MISS_TOLERANCE_US` (2 ms: the 1 ms service tick plus one in-flight
frame, far below the 500 ms P2014 watchdog). Before 2026-12-09 even one
microsecond counted. `write_late_us`/`write_late_max_us` still report every
microsecond. The counter is diagnostic only: no state, fault or permissive
decision reads it. It is not a timeout count or a count of lost writes.

A RUN write reply that is lost (timeout) or garbled (CRC, parity or framing
error) is handled the same way: when the run is established and the watchdog
budget allows, one bounded status readback verifies the drive is still
operating, without replaying RUN. Only a failed readback latches 0202.
`write_ack_timeouts` and `write_ack_corrupted` count the two causes;
`MODBUS_RECOVERY reason=` names the original error.

Communication-loss window (owner decision 2026-12-09):
`V20_COMM_LOSS_TIMEOUT_MS` = 500 ms, equal to P2014. A transport error
(timeout, CRC, parity/framing, invalid frame) no longer latches at once while
the last valid V20 reply is younger than the window. Inside it
`communication_ok` stays 1, reads are retried, and the next cyclic write
re-sends the current absolute STW/HSW, unconfirmed until acknowledged; this
also covers the first RUN write and setpoint changes, which the readback
cannot verify. Once the window expires the driver latches exactly as before
(run lock, bounded OFF1 retries, 0202), checked every 1 ms service call.
A lost or garbled reply to an OFF1 write, or to a RUN write still in flight
when a stop was requested, is tolerated the same way (owner decision
2026-12-09, bench F#6 during ramp-down): OFF1 is re-sent as soon as the
160 ms late-reply quarantine ends, with fresh bounded attempts, and RUN is
never sent while a stop is pending or latched. The quarantine is kept on
purpose: an FC16 echo carries no STW, so a late RUN echo could otherwise be
accepted as the OFF1 acknowledgement. Never tolerated: fault-ACK writes,
Modbus exceptions and register/configuration mismatches. A stop request
inside the window sends OFF1 as soon as the quarantine allows, as before. Each failure costs its detection time plus that
quarantine, so two consecutive timeouts (about 2 x 240 ms) can already use
up the window; garbled replies are detected faster. At equal values the V20
may raise its own F72 at about the same moment. `tolerated=` in
`FAULT_MODBUS_TIMING` and `recovery.transport_errors_tolerated` count
absorbed errors. Small service quantization,
enqueue delays, a pending read/write, RTU silence or recovery can all contribute.
New diagnostics expose last/max write lateness, lateness over one service tick,
and per-write accumulated blockers: bit 0 read, bit 1 write, bit 2 recovery,
bit 3 bus silence. `busy_delays`, `recovery_delays` and `silence_delays` count
writes affected by those blockers. A late write with no recorded bus blocker
points toward scheduling/enqueue latency; logs are needed to identify the
reported historical 394 events individually.

`MODBUS_TIMING` on the low-priority console reports owner service duration/max,
all-cycle service gap/max, jitter/max, overruns, stack high-water bytes (sampled
once per second), first observed RX latency/max, completed RTT and write timing.
`FAULT_MODBUS_TASK` retains the corresponding first-fault evidence. UART times
are measured from enqueue to software observation, not physical stop-bit or
slave-processing timestamps; physical bus capture is needed to separate these.
Service execution includes retry initialization, safety checks, UART work and the
periodic stack scan, ending before the final bounded status/mailbox publication.

Deterministic native results with a 100 Hz request publisher and 1 kHz UART
service (8E1 at the existing local 38400-baud configuration):

| Write target | Injected reply latency | Writes/s | Status reads/s | Maximum write gap |
| --- | ---: | ---: | ---: | ---: |
| 100 ms | 8 ms | 10.0 | 10.0 | 100 ms |
| 100 ms | 30 ms | 10.0 | 10.0 | 100 ms |
| 100 ms | 70 ms | 7.0 | 6.9 | 144 ms |
| 40 ms | 8 ms | 25.0 | 10.0 | 40 ms |
| 40 ms | 30 ms | 19.2 | 9.6 | 64 ms |
| 40 ms | 70 ms | 7.0 | 6.9 | 144 ms |

These runs measured a virtual 1000 us maximum service gap, zero injected jitter
and zero deadline-observation lateness for a timeout landing on a service slot.
A separate +/-200 us jitter injection is recorded as 200 us, while an injected
6 ms enqueue delay still trips the 5 ms execution guard. Native results do not
measure actual ESP32 CPU execution or loaded-system jitter.

The production write interval stays **100 ms**. `V20_COMMAND_PERIOD_MS=40` is an
opt-in build override, covered by the `modbus_task_40ms` host case. With
25 writes/s plus 10 status reads/s, ideal 38400-baud wire utilization is about
19.9%, versus 10.9% at 100 ms, before turnaround and silence. An 80 ms response
timeout precludes a guaranteed 40 ms interval. One overdue status read is allowed
after an acknowledged write when it fits the watchdog budget, so a short write
period cannot starve independent feedback. No transaction overlaps or stale
queued commands are used to achieve the shorter interval.

On the physical wind tunnel, compare `MODBUS_TIMING` at steady load and during
network/I2C activity. Measure service gaps, control execution/jitter, first RX,
RTT, write lateness/blockers and STOP response, then correlate with an RS-485
capture. Confirm quarantine, dropped ACK recovery, real faults, relay/E-stop,
RESET/START and P2014 behavior before enabling a faster write target. Firmware
builds and native tests do not constitute hardware validation.
