# Wind Tunnel Software Review (Phase 1)

| Item | Value |
|---|---|
| Scope | Entire repository: ESP32 firmware, host tests, HMI backend and native UI, deployment scripts, tools, simulation, CI and repository content |
| Baseline | `main` at `2975589` ("Reduce unchanged output I2C writes"), 2026-12-08 |
| Branch | `standardization` (documentation only, no production code changed) |
| Phase | 1 of 4: analysis only. Phase 2 starts only after explicit approval |
| Companion documents | [CODING_STANDARD.md](CODING_STANDARD.md), [REFACTORING_PLAN.md](REFACTORING_PLAN.md) |

This review is an engineering assessment, not a safety certification. Nothing in it claims MISRA, IEC 61508 or any other formal compliance. Hardware behaviour, wiring, relay polarity, V20 parameters and the hardwired emergency-stop chain can only be validated on the physical installation.

---

## 0. How this review was done

| Activity | Result |
|---|---|
| Read every firmware source and header (`ESP32/src`, `ESP32/include`, 11.8 k lines of C) | Findings below, with file and line numbers on `2975589` |
| Read HMI backend, native UI entry points, deployment scripts and tools (10 k lines of Python) | Findings below |
| Inventoried all 2 440 tracked files, including `output/`, `.codex-attachments/`, `Simulation/` and `simulation/` | Archive candidates in section 14 |
| Ran the firmware host regression suite on Linux with GCC (`-std=c11`), using the existing `tests/host` stubs and the case list from `run_host_tests.ps1` | 41 cases: **34 pass, 0 fail, 7 not compilable on Linux** (they include `<windows.h>` for threads). The Windows MSVC job in CI passes on `main` |
| Compiled every production source with GCC `-Wall -Wextra` against the host stubs | No warnings in production code. The only warnings come from incomplete host stubs (`SafetyIO.c`, `HeartbeatTask.c`). `Ethernet.c`, `OtaUpdate.c` and `PiCommunicationTask.c` could not be checked this way because the stubs lack lwIP/SPI/OTA headers |
| Ran the HMI test suite (Python 3.13, `requirements-test.txt`, `QT_QPA_PLATFORM=offscreen`) | 119 tests discovered. All non-Qt tests pass. 20 skipped and 2 import errors are caused by the container lacking `libEGL` for PySide6, not by the code |
| Ran `deploy/test_migrate_config.py` | 7 tests pass |
| Ran Ruff (isolated, rules `E,F,W,B,I`) on `HMI/` | 659 findings, of which 12 unused imports and 1 unused variable are real; the rest are style (section 12) |
| Measured struct sizes on the host (x86-64, so pointers are 8 bytes; ESP32 sizes are slightly smaller) | `Telemetry` 1 728 B, `FirstFaultSnapshot` 1 352 B, `MotorStatus` 608 B, `PitotSample` 92 B, `SafetySnapshot` 56 B, `MotorRequest` 16 B |
| Measured the effect of a proposed `.clang-format` on the firmware | 19 of 28 sources and 11 of 30 headers change; about 750 of 11 800 lines are rewritten. The existing code is already close to the proposed style |
| Measured the effect of `ruff format` on the HMI | 43 of 51 Python files change; about 2 950 lines rewritten. That is large churn and needs a decision (section 18) |
| Checked CI history through the GitHub API | See finding D-02 |
| PlatformIO firmware build | Not run in this container (ESP-IDF toolchain not installed). The CI job "ESP32 PlatformIO compile (no upload)" passed on the latest `main` run |

**Not on `main`:** Robbe's laptop checkout (`C:\Software\AEM_windtunnel2026`) holds uncommitted work from other threads: a Pitot SENSOR-fault (0x0401) fix and half-finished DO1 acknowledgement (0x0303) edits. They were not reviewed and were not touched. Commit `2975589` on `main` already contains a DO1 ACK-heartbeat change; the laptop edits must be reconciled with it before they are committed.

---

## 1. Executive summary

The firmware is in better shape than a typical incrementally developed student project. The safety-relevant core is conservative: START only comes from a debounced physical edge, RESET is never START, every boot requires a physical RESET, the E-stop and safety-relay inputs are latched in an ISR, the safety snapshot has an explicit freshness check, the V20 RUN path is gated by freshness, epoch and safety in two independent tasks, and remote START is rejected at compile time. Host tests are extensive (41 cases).

The main weaknesses are not in the safety logic but around it:

1. **Process.** The HMI CI job has been red since 2026-11-16 because `pypdf` is not installed (D-02). Recent commits are titled "fix" and add build artefacts and a 15 MB video to Git. About 190 MB of `output/` content (build trees, `.exe`, `.obj`, logs, one-off patch scripts, a stale firmware snapshot) is tracked.
2. **Configuration state on `main`.** `main` builds a firmware with `SAFETY_IO_COMMISSIONED=1`, `V20_RUN_COMMISSIONED=1` and `V20_FAULT_ACK_VERIFIED=1` for the motor-disconnected bench, with input polarities still marked "provisional" (SA-01). A default build from `main` is therefore a commissioned build.
3. **Data volume through queues.** A 600-byte `MotorStatus` is copied into a queue 1 000 times per second, and a 1.7 kB `Telemetry` record is copied 200 times per second and read by four tasks. Each copy runs inside a FreeRTOS critical section (S-01).
4. **Naming.** The suffix `_ms` means milliseconds in most places and metres per second in others, sometimes in the same structure (M-01). There are several representations of the same state, Dutch identifiers and inconsistent module prefixes.
5. **One latent timing defect.** The state-entry timestamp is a 32-bit millisecond value that is widened to microseconds for the V20 start/stop confirmation. After 49.7 days of uptime a stale V20 acknowledgement can satisfy that confirmation (D-01).

### Top findings by severity

| ID | Severity | Type | Summary |
|---|---|---|---|
| SA-01 | **High** | Safety configuration | `main` builds with all commissioning flags enabled for the bench; polarities still provisional |
| D-02 | **High** | Confirmed defect (process) | CI HMI job red since 2026-11-16: `pypdf` missing; no automated HMI verification for three weeks |
| D-01 | Medium | Confirmed defect | 32-bit ms state-entry time widened to µs for V20 start/stop confirmation; wraps after 49.7 days |
| D-04 | Medium | Confirmed defect (repository) | `Simulation/` and `simulation/` differ only in case; they collide on Windows checkouts |
| D-05 | Medium | Rule violation | DI GPIO numbers 4..11 hardcoded in `SafetyIO.c`, duplicating `MachinePins.h` |
| S-01 | Medium | Suspected (timing) | Large structs copied through queues at 1 kHz/100 Hz inside critical sections |
| S-02 | Medium | Suspected (timing) | NVS flash writes (fan-calibration commit) stall core 1 tasks; can raise CONTROL_OVERRUN in READY |
| S-03 | Medium | Suspected (correctness) | Pitot zero offset is captured at every boot without checking that the fan is stationary |
| S-04 | Medium | Safety-related design | HMI can change the Pitot feedback filter cutoff while RUNNING, bypassing the state machine |
| S-11 | Medium | Requirements mismatch | Pressure taps are swept continuously, not acquired on request; no request identifier |
| M-01 | Medium | Consistency | `_ms` means both milliseconds and m/s, including in HMI wire fields |
| M-05 | Medium | Duplication | Same machine/drive state represented several times (`MotorStatus`, `ReadyDiagnostics`, `Telemetry`) |

The complete list follows in sections 4 to 13.

**Resolution status (2026-12-08).** This review is kept as written; line references below describe the code at review time. The Phase 3 commit on `standardization` resolves these findings in software. All are host-tested, and bench validation is still outstanding (see [REFACTORING_PLAN.md](REFACTORING_PLAN.md), "Phase 3 status"):

| Finding | Plan item | Resolution |
|---|---|---|
| D-01 | P3-03 | 64-bit entry time from `StateMachine_EnteredUs()`; host test across the 2³² ms wrap |
| D-05 | P3-04 | DI mask and bit index derived from `MachinePins.h`, contiguity `_Static_assert` |
| S-04 | P3-10 | FILTER refused in STARTING/RUNNING/STOP (`ERR MODE_OR_STATE`) |
| S-07 | P3-08 | Bounded writer-mutex wait; timeout goes to the existing output-failure path and still writes DO1 off |
| S-12f | P3-12 | HMI `POST /api/tunnel/stop` sends `STOP` through the controlled-stop path |
| M-06, §21 | P3-02 | Static queues in `TaskQueues.c`; message types in `TaskMessages.h` |
| §15 | P3-17 | `-Werror` for project sources; clang-tidy and Cppcheck stay advisory |

---

## 2. Current architecture

### 2.1 System context

| Component | Role | Safety ownership |
|---|---|---|
| Hardwired E-stop circuit and safety relay | Removes power independently of software | **Authoritative.** Software only monitors it |
| Waveshare ESP32-S3 (ESP-IDF 5 via PlatformIO `espressif32@6.12.0`, FreeRTOS, 1 kHz tick, 240 MHz) | Machine state, interlocks, Pitot acquisition, airspeed/frequency control, V20 Modbus master, DO1 VFD-enable relay | Owns machine state and the software interlocks |
| Siemens SINAMICS V20 | Fan drive. Modbus RTU 38 400 baud, even parity, slave 1. OFF1 by STW, In1/OFF2 through relay 11K3 driven by DO1 | OFF2 through DO1 is an operational permissive, **not** certified STO |
| Raspberry Pi or Windows PC | FastAPI backend (`HMI/main.py`, localhost:8000) and native PySide6 UI (`HMI/desktop.py`) | Never drives safety outputs. Cannot START or RESET |
| MS4525DO-type Pitot sensor at I2C 0x28 | Airspeed feedback | Stale or invalid data is rejected in firmware |
| Optional ABP2 sensors behind two TCA9548A multiplexers | Airfoil pressure taps | Disabled (`PRESSURE_TAPS_ENABLED=0`) |

### 2.2 Firmware tasks

| Task | Core | Prio | Stack (B) | Trigger / period | Responsibility | TWDT |
|---|---|---|---|---|---|---|
| ISR `ControlClockInterrupt` | 1 (timer) | ISR | n/a | GPTimer, every 5 ms | Alternately notifies SensorTask and ControlTask | n/a |
| ISR `input_isr` | 0 | ISR | n/a | Any edge on E-stop, relay, STOP | Latches E-stop, relay and STOP; records GPIO event | n/a |
| ModbusTask | 1 | 6 | 4 096 | `vTaskDelayUntil` 1 ms | Sole UART owner. One RTU step per cycle; arm/disarm mailbox; publishes `MotorStatus` | Yes |
| InputHandlerTask | 0 | 5 | 3 072 | `vTaskDelayUntil` 10 ms | Reads DI1..DI8, debounces START/RESET, publishes `SafetySnapshot`, writes DO image (DO1 + lamps) | Yes |
| ControlTask | 1 | 4 | 6 144 | Task notification every 10 ms | Pitot acquisition, command processing, state machine, setpoint curves, PI controller, motor request, telemetry | Yes |
| SensorTask | 0 | 3 | 4 096 | Task notification every 10 ms | Pressure-tap sweep, one I2C transaction per call (no-op while taps are disabled) | No |
| PiCommunicationTask | 0 | 2 | 8 192 | Blocking `recv` with 10 ms timeout | Ethernet init, TCP server port 5000, command parsing, 50 Hz telemetry text, fan-calibration commands | No |
| HeartbeatTask | 0 | 1 | 3 072 | 100 ms | Onboard RGB LED status | No |
| OtaUpdateTask | 0 | 1 | 8 192 | Event | Maintenance OTA (compiled out unless `OTA_MAINTENANCE_ENABLED`) | No |
| OtaMarkValidTask | 0 | 1 | 3 072 | Once | Marks image valid or rolls back | No |
| FaultDiagnosticsTask | 0 | 1 | 4 096 | 100 ms | Serial console: fault records, live status, `DETAIL` command | No |
| `app_main` | 0 | 1 | default | 5 s | Heap integrity check and stack high-water report | No |

Start-up order (`ApplicationTasks.c:182`): `SafetyIO_Init` → `I2CBus_Init` (also loads the inactive DO image) → `FanCalibration_Init` (NVS) → queues → event groups → tasks. Queue and event-group creation are checked with `ESP_ERROR_CHECK`, so a failure aborts and reboots before any task runs; after a reboot the machine is in INIT and needs a physical RESET.

### 2.3 Machine state machine

The firmware has **eight** states, not the six named in the project standard. `STOPPED_PREPARE` and `STARTING` were added to make V20 OFF1 preparation and RUN confirmation explicit.

```mermaid
stateDiagram-v2
    [*] --> INIT
    INIT --> FAULT: always (STARTUP_RESET_REQUIRED)
    FAULT --> WAIT: physical RESET accepted and all permissives healthy
    WAIT --> STOPPED_PREPARE: reset accepted, healthy, stopped process permissives
    STOPPED_PREPARE --> WAIT: STOP or stop circuit open
    STOPPED_PREPARE --> READY: V20 OFF1 acknowledged and stopped
    STOPPED_PREPARE --> FAULT: 5 s timeout (DRIVE_INHIBIT)
    READY --> STARTING: fresh physical START, configuration valid
    READY --> FAULT: START with invalid configuration
    STARTING --> RUNNING: RUN acknowledged and fresh actual >= 9.8 Hz
    STARTING --> STOP: STOP or stop circuit open
    STARTING --> FAULT: 5 s without RUN ack or 20 s total (START_TIMEOUT)
    RUNNING --> STOP: STOP or stop circuit open
    STOP --> READY: V20 stop confirmed, below 0.1 Hz
    STOP --> FAULT: 30 s timeout (VFD)
    note right of FAULT
        Any state enters FAULT on E-stop, relay feedback,
        interlock, timing, drive, Modbus, sensor (AUTO), Pi heartbeat.
        E-stop has priority over the first latched fault.
    end note
```

Implementation: `ESP32/src/StateMachine.c:248` (`StateMachine_Step`), pure function of `MachineInputs`, unit tested on the host.

### 2.4 Architecture and inter-task communication diagram

```mermaid
flowchart LR
    subgraph HW[Hardware]
        DI[DI1..DI8 GPIO 4..11]
        GPT[GPTimer 5 ms]
        I2C[(I2C bus 0)]
        UART[(UART1 RS-485)]
        ETH[(W5500 Ethernet)]
        LED[RGB LED]
    end

    subgraph C0[Core 0]
        ISR1([input_isr])
        IH[InputHandlerTask p5 10 ms]
        ST[SensorTask p3 10 ms]
        PI[PiCommunicationTask p2]
        HB[HeartbeatTask p1 100 ms]
        FD[FaultDiagnosticsTask p1]
    end

    subgraph C1[Core 1]
        ISR2([ControlClockInterrupt])
        CT[ControlTask p4 10 ms]
        MT[ModbusTask p6 1 ms]
    end

    DI --> ISR1
    DI --> IH
    ISR1 -- "spinlock: latches, GPIO event ring" --> IH
    ISR1 -- "SafetyIO_Fault / SafetyIO_Stop" --> CT
    ISR1 -- "SafetyIO_StopPending" --> MT
    GPT --> ISR2
    ISR2 -- "notify (odd phase)" --> ST
    ISR2 -- "notify (even phase)" --> CT

    IH -- "Q safety_status (1, overwrite)" --> CT
    IH -- "Q safety_status" --> MT
    IH -- "EG ButtonEventGroup START/RESET/STOP" --> CT
    IH -- "mutex + I2C write DO image" --> I2C
    CT -- "Q motor_requests (1, overwrite)" --> MT
    CT -- "Q motor_requests" --> IH
    CT -- "spinlock mailbox: arm, disarm, recheck, ack, start/stop confirm" --> MT
    MT -- "Q motor_status (1, overwrite)" --> CT
    MT --> UART
    CT -- "I2C try-read Pitot" --> I2C
    ST -- "I2C try-read/write taps" --> I2C
    ST -- "Q pressure_taps (1, overwrite)" --> PI
    CT -- "Q pitot_samples (1, overwrite)" --> PI
    CT -- "Q telemetry (1, overwrite)" --> PI
    CT -- "Q telemetry" --> IH
    CT -- "Q telemetry" --> HB
    CT -- "Q telemetry" --> FD
    MT -- "Q motor_status" --> PI
    MT -- "Q motor_status" --> FD
    PI -- "Q commands (16, FIFO)" --> CT
    PI -- "Q pi_heartbeat (1, overwrite)" --> CT
    PI -- "EG events STOP_REQUEST" --> CT
    PI --> ETH
    HB --> LED
    IH -. "EG ThreadEventGroup ready bits" .-> CT
    ST -. "EG ThreadEventGroup ready bits" .-> CT
    PI -. "EG ThreadEventGroup ready bits" .-> CT
```

### 2.5 Task communication overview (current implementation)

Sizes are host-measured (x86-64); ESP32 sizes are slightly smaller.

| Channel | Mechanism | Producer | Consumers | Length × item | Update rate | Send / receive timeout | Overflow policy | Max data age (check) | Failure behaviour |
|---|---|---|---|---|---|---|---|---|---|
| `safety_status` | Queue, `xQueueOverwrite` / `xQueuePeek` | InputHandlerTask | ControlTask, ModbusTask | 1 × 56 B | 100 Hz | 0 / 0 | Latest value | `INPUT_TIMEOUT_MS` = 100 ms on `tick_ms` (`SafetyTime_Fresh`) | Stale → INTERLOCK fault; ModbusTask disarms |
| `motor_requests` | Queue, overwrite / peek | ControlTask (twice per cycle) | ModbusTask, InputHandlerTask | 1 × 16 B | 200 Hz | 0 / 0 | Latest value | Modbus: `V20_MAX_REQUEST_AGE_MS` = 50 ms. InputHandler: `CONTROL_CLOCK_TIMEOUT_MS` = 50 ms | Stale → no RUN, DO1 released |
| `motor_status` | Queue, overwrite / peek | ModbusTask | ControlTask (via `ModbusTask_GetStatus`), PiCommunicationTask, FaultDiagnosticsTask | 1 × 608 B | **1 000 Hz** | 0 / 0 | Latest value | Publication age < 50 ms (`task_published_ms`); status age < `MOTOR_STATUS_TIMEOUT_MS` = 600 ms | Stale → communication not OK, run locked |
| `telemetry` | Queue, overwrite / peek | ControlTask (twice per cycle) | InputHandlerTask (lamps), HeartbeatTask, PiCommunicationTask, FaultDiagnosticsTask | 1 × 1 728 B | 200 Hz | 0 / 0 | Latest value | **None** for lamps; HeartbeatTask checks `control_cycle_count` progress | Lamps show last published state if ControlTask stalls (DO1 is not affected) |
| `pitot_samples` | Queue, overwrite / peek | ControlTask | PiCommunicationTask, FaultDiagnosticsTask | 1 × 92 B | 100 Hz | 0 / 0 | Latest value | `SENSOR_TIMEOUT_MS` = 150 ms from last valid measurement | ControlTask itself owns the sample; consumers are diagnostic |
| `pressure_taps` | Queue, overwrite / peek | SensorTask | PiCommunicationTask | 1 × 144 B | Per completed channel (~1 per 70 ms) | 0 / 0 | Latest value | `TAP_TIMEOUT_MS` = 2 000 ms per channel | Stale channel removed from valid mask |
| `pi_heartbeat` | Queue, overwrite / peek | PiCommunicationTask | ControlTask, PiCommunicationTask | 1 × 20 B | Per received line | 0 / 0 | Latest value | `COMMAND_TIMEOUT_MS` = 2 000 ms; disconnect sequence | `PI_CONNECTION` fault |
| `commands` | Queue, FIFO, `xQueueSend` / `xQueueReceive` | PiCommunicationTask | ControlTask (≤ 16 per cycle) | 16 × 16 B | Event | 0 / 0 | **Rejected** with `ERR BUSY` reply; queue reset on connect/disconnect | None (commands have no timestamp) | Command lost, HMI informed |
| `events` bit `STOP_REQUEST` | Event group | PiCommunicationTask (STOP, connect, disconnect) | ControlTask (clear on read) | 1 bit | Event | n/a | Idempotent | n/a | STOP never depends on queue space |
| `handle_ButtonEventGroup` | Event group | InputHandlerTask | ControlTask (clear on read) | 3 bits | Event | n/a | Idempotent | n/a | START/RESET bits are redundant (D-03); STOP bit used |
| `handle_ThreadEventGroup` | Event group (sticky) | InputHandler, Sensor, Pi tasks | ControlTask, OtaUpdateTask | 3 bits | Once | `INIT_TIMEOUT_MS` = 15 s | n/a | n/a | Missing bit → INITIALIZATION fault, timer not started |
| `handle_SystemEventGroup` | Event group | PiCommunicationTask, SensorTask | ControlTask clears and **ignores** | 2 bits | Event | n/a | n/a | n/a | Dead signalling (M-09) |
| Control clock | Task notification from ISR | GPTimer ISR | SensorTask, ControlTask | counting | 100 Hz each | `CONTROL_CLOCK_TIMEOUT_MS` = 50 ms | Missed ticks counted | n/a | > 1 consecutive missed tick → CONTROL_OVERRUN; none in 50 ms → CLOCK_TIMEOUT |
| ModbusTask mailbox | Spinlock-protected struct (`ModbusTask.c:67`) | ControlTask (actions) / ModbusTask (feedback) | Each other | n/a | 100 Hz / 1 kHz | Non-blocking | Latest value; arm cleared by epoch match | Feedback age < 50 ms | Stale feedback → arm refused, start/stop not confirmed |

### 2.6 Intentionally shared resources

| Resource | Protection | Users | Assessment |
|---|---|---|---|
| I2C bus 0 | FreeRTOS mutex (priority inheritance), `I2CBus.c:35` | InputHandlerTask (waits ≤ 10 ms), ControlTask Pitot and SensorTask taps (never wait) | Appropriate. Keep. Sensor reads report BUSY instead of blocking the control loop |
| DO image and status | `writer_lock` mutex + `state_lock` spinlock, `DigitalOutputs.c` | InputHandlerTask writes; ControlTask, Pi, FaultDiag read | Spinlock appropriate. The writer mutex is redundant with a single writer and waits forever (S-07) |
| E-stop, relay and STOP latches, GPIO event ring | Spinlock shared with ISR, `SafetyIO.c:34` | ISR, InputHandler, ControlTask, ModbusTask | Appropriate. A queue cannot replace an ISR latch for this purpose |
| Pitot diagnostics and filter cutoff | Spinlock, `PressureSensors.c:38` | ControlTask writes; Pi task sets filter and reads | Acceptable for diagnostics; filter setter is a design concern (S-04) |
| Fan-calibration table and gate | Spinlock, `FanCalibration.c:58` | PiCommunicationTask, ControlTask | Acceptable |
| Fault recorder ring | Spinlock, `FaultRecorder.c:38` | ControlTask writes; diagnostics read | Acceptable |
| I2C per-address diagnostics | Spinlock | All I2C users | Acceptable |
| `ota_task_alive`, `ota_valid_task_alive` | `volatile bool` | OTA tasks, diagnostics | Diagnostic only; acceptable |

---

## 3. Existing conventions (observed)

| Aspect | Firmware (C) | HMI (Python) |
|---|---|---|
| Language level | C11 / GNU11, ESP-IDF; **not C++** | Python 3.12 (CI), type hints in places, Pydantic models |
| Types | `PascalCase` (`PitotSample`, `MotorStatus`), but `SystemState_t`, `FaultReason_t` use a `_t` suffix | `PascalCase` classes |
| Public functions | `Module_Verb()` (`SafetyIO_Read`, `ModbusTask_Arm`) | `snake_case` |
| File-local functions | Mixed: `Control_ReadInputs`, `transition`, `safety_healthy`, `ResetAveraging`, `ModbusTask_Cycle` | `_snake_case` |
| Variables and fields | `snake_case`, often with unit suffix (`pressure_pa`, `now_ms`, `actual_hz`) | `snake_case` |
| Constants | `UPPER_SNAKE_CASE` macros, mostly with units | `UPPER_SNAKE_CASE` in a few modules |
| Enum constants | Mostly module-prefixed (`STATE_`, `FAULT_`, `PITOT_ACQ_`, `I2C_RESULT_`), but some are not (`SAFETY_SNAPSHOT_INVALID`, `PH_IDLE`, `CMD_STOP`) | n/a |
| Headers | `#pragma once`, banner-comment sections (`// System includes`, `// FreeRTOS includes`, `// Application includes`) | n/a |
| Braces / indentation | 4 spaces; mostly Allman braces, newer code K&R in places | 4 spaces; many one-line compound statements |
| Error handling | `bool` returns + per-module diagnostic enums; `ESP_ERROR_CHECK` at start-up; faults as `FaultReason_t` | `ValueError` mapped to HTTP 400, `OSError` to 503 |
| Logging | `ESP_LOGx` with string-literal tags | `logging` root logger in a few places |
| Configuration | `AppConfig.h` (parameters), `MachinePins.h` (pins), compile-time `#error`/`_Static_assert` validation | `config/config.json` + Pydantic `Config` |
| Tests | 41 host C cases (MSVC script), 3 Python source-layout/IO checks | `unittest`, 119 tests |

The conventions are mostly consistent within the firmware. The standard in [CODING_STANDARD.md](CODING_STANDARD.md) codifies them and resolves the mixed cases.

---

## 4. Confirmed defects

Each finding lists location, current implementation, problem, proposal, justification, risk class and expected functional impact.

### D-01 32-bit state-entry time used as a 64-bit µs confirmation threshold (Medium)

- **Location:** `ESP32/src/ControlTask.c:618`, `:661`, `:663`; `ESP32/src/V20Modbus.c:1528`, `:1543`; `StateMachine.entered_ms` (`StateMachine.h:140`).
- **Current:** `entered_ms` is `(uint32_t)(esp_timer_get_time() / 1000)`. ControlTask passes `(int64_t)entered_ms * 1000LL` to `ModbusTask_StopConfirmed` and `ModbusTask_StartConfirmed`. The driver confirms only if `last_stop_ack_us >= stop_entered_us` (likewise for RUN).
- **Problem:** After 2³² ms (49.7 days) `entered_ms` wraps to a small number while `last_stop_ack_us` keeps counting in 64-bit µs. The comparison then accepts an OFF1/RUN acknowledgement that **predates** entry into STOP or STARTING. The other conditions (fresh status after the ACK, operation-enabled bit, frequency below 0.1 Hz) still apply, so the practical effect is limited to accepting an older acknowledgement, but the intended "ACK after entry" guarantee is lost.
- **Proposal:** Record the state-entry time as `int64_t entered_us` (same base as the driver) or pass the state-machine `epoch` as the correlation token.
- **Justification:** CERT INT30-C/INT31-C (wrap and conversion), consistent timebase rule in the coding standard.
- **Risk class:** Medium (latent; requires 49.7 days continuous uptime).
- **Functional impact of fix:** None in normal operation. **Touches state-machine timing inputs → needs approval.**

### D-02 CI HMI job red since 2026-11-16 (High, process)

- **Location:** `.github/workflows/windtunnel-tests.yml:24`; `HMI/requirements-test.txt`; `HMI/tests/test_aerodynamics.py:14`.
- **Current:** CI installs `requirements-desktop.txt`. `test_aerodynamics.py` imports `pypdf`, which is only in `requirements-test.txt`.
- **Problem:** The step "Run complete HMI unit and integration suite" fails on every push since commit `ad250ba` (2026-11-16). Five consecutive `main` runs are red. Regressions in the HMI are not detected.
- **Proposal:** Install `requirements-test.txt` in the HMI job (it includes `requirements-desktop.txt`). Verified locally: with `pypdf` installed, all non-Qt tests pass.
- **Risk class:** High (verification gap), trivial fix.
- **Functional impact:** None (CI only).

### D-03 Button event bits have no effect (Low)

- **Location:** `ESP32/src/ControlTask.c:466-467`.
- **Current:** `ctx->start = ((buttonBits & EVT_START_BUTTON) != 0 || fresh_start) && fresh_start;`
- **Problem:** The expression reduces to `fresh_start`. The START/RESET event bits published by `SafetyIO_PublishButtonEvents` are dead signals; the sequence counter is the only authority (which is the safer design). Two representations of the same event.
- **Proposal:** Remove the START/RESET bits from `handle_ButtonEventGroup` (keep STOP), simplify the expression, keep the sequence logic unchanged.
- **Risk class:** Low. **Functional impact:** none.

### D-04 Case-colliding directories `Simulation/` and `simulation/` (Medium, repository)

- **Location:** repository root.
- **Problem:** On Windows and default macOS file systems both paths map to one directory. Git then reports phantom modifications and may lose one of the files on checkout. The project is developed on Windows.
- **Proposal:** Keep one directory (`simulation/`, lower case like the other tool folders) and archive the superseded script (section 14).
- **Risk class:** Medium. **Functional impact:** none on firmware/HMI.

### D-05 Digital-input GPIO numbers hardcoded outside `MachinePins.h` (Medium)

- **Location:** `ESP32/src/SafetyIO.c:69` (`0xffULL << 4`), `:99` (`gpio - 4u`), `:170` (`gpio_get_level(i + 4)`).
- **Problem:** Violates the rule "pins only in `MachinePins.h`". If any DI pin moves, `raw_levels` bit positions silently map to the wrong function. `BOARD_DI_PINS` exists in `MachinePins.h:30` but is unused.
- **Proposal:** Derive the mask and bit index from `MachinePins.h` (`DI_FIRST_GPIO`/`DI_COUNT` or the `BOARD_DI_PINS` table) and add a `_Static_assert` that all DI pins are contiguous. Behaviour stays identical.
- **Risk class:** Medium (maintainability of a safety input path). **Functional impact:** none. Touches the safety-input module → needs approval and an I/O test on hardware.

### D-06 V20 status-word bits duplicated as magic numbers (Low)

- **Location:** `ControlTask.c:638`, `:862`, `:1234` (`0x0008u`, `0x0040u`); `ModbusTask.c:331` (`8u`). Definitions are private in `V20Modbus.c:49-56`.
- **Proposal:** Move the ZSW bit definitions to `V20Modbus.h` (one definition) and use them everywhere. Same for the HSW scaling `16384` used six times in `V20Modbus.c`.
- **Risk class:** Low. **Impact:** none.

### D-07 Documentation drift (Low)

- `ESP32/README.md:10` says the Pitot is "averaged in groups of five for 20 Hz telemetry". The code uses a rolling 5-sample average updated every 10 ms, and telemetry is sent every 20 ms (50 Hz).
- `ESP32/README.md:26` says SensorTask "acquires and publishes sensor samples"; the Pitot is acquired by ControlTask, SensorTask only handles taps.
- Project standard names six states; the firmware has eight (section 2.3).
- **Proposal:** Correct the documents. **Impact:** none.

### D-08 Unused configuration and code (Low)

Verified by searching `src/`, `include/` and `tests/` (macros that are only mentioned in comments count as unused):

| Item | Location | Status |
|---|---|---|
| `MODBUS_RESPONSE_TIMEOUT_MS` | `AppConfig.h:117` | Unused ("legacy") |
| `VFD_STATUS_PERIOD_US` | `AppConfig.h:125` | Unused ("legacy") |
| `MODBUS_WATCHDOG_MS` | `AppConfig.h:133` | Unused ("legacy") |
| `MODBUS_SILENCE_US` | `AppConfig.h:129` | Unused in production; duplicated by `V20_FRAME_GAP_US` in `V20Modbus.c:68`; referenced by 2 tests |
| `MAX_OUTPUT` | `AppConfig.h:290` | Unused |
| `FREQUENTIE_NOM` | `AppConfig.h:317` | Unused |
| `SENSOR_FREQUENCY_HZ`, `SENSOR_PERIOD_MS` | `AppConfig.h:374-378` | Unused ("legacy") |
| `MOTOR_VARIANT_CONFIRMED` | `AppConfig.h:328` | Unused |
| `J_TOTAL_KGM2` | `AppConfig.h:331` | Unused in production; 1 test |
| `WAIT_DIAGNOSTICS_INTERVAL_MS` | `AppConfig.h:607` | Unused (WAIT dumps were removed) |
| `STATUS_LED_ACTIVE_LEVEL` | `AppConfig.h:707` | Unused |
| `BOARD_DI_PINS`, `SPARE_DI_GPIO` | `MachinePins.h:29-30` | Unused (see D-05) |
| `EVT_NEW_COMMAND`, `EVT_SENSOR_UPDATED` | `ApplicationTasks.h:39-40` | Set, then cleared and ignored |
| `CMD_START` handling | `PiCommunicationTask.c:152-157` | Unreachable: the parser never produces `CMD_START`. Keep as defence in depth or remove with a test |
| HMI unused imports | 12 × `F401`, e.g. `desktop.py:23`, `native_aerodynamics.py:3`, `tools/ota_upload.py:10` | Unused |
| HMI unused variable | `HMI/main.py:104` (`measurement`) | Unused |

**Proposal:** Remove after approval in Phase 2, one commit per group. **Impact:** none.

### D-09 Other confirmed minor defects (Low / Cosmetic)

| ID | Location | Issue | Class |
|---|---|---|---|
| D-09a | `ESP32/src/main.c:47` | Stack monitor omits ModbusTask (handle is `static` in `ApplicationTasks.c:50`), although ModbusTask publishes its own high-water mark | Low |
| D-09b | `ESP32/include/AppConfig.h:36-45` and every section | Section banners were inserted inside `#ifndef` blocks and after their own description comments; there are two sections numbered `07` (`:249`, `:311`) | Cosmetic |
| D-09c | `.vscode/settings.json` | Absolute personal path (`S:/HBO/...`) committed | Low |
| D-09d | `ESP32/platformio.ini:13-16` | `upload_port`/`monitor_port = COM6` committed; machine-specific | Low |
| D-09e | `ControlTask.c:1132-1133`, `:1175-1176` | `relay_feedback_ok == safety_relay_ok` and `sensor_data_fresh == sensor_ok` are identical copies | Low |
| D-09f | Recent history | Commit messages "fix", "log fix", "Update AppConfig.h" do not follow the agreed `feat:/fix:/refactor:/test:/docs:` format | Process |
| D-09g | `HMI/main.py:659-662` | `/api/system/exit-hmi` kills `chromium`; the operator UI is native PySide6 (`deploy/PI-INSTALLATION.md:15`) | Low |

---

## 5. Suspected problems and reliability concerns

These need measurement or hardware confirmation before anything is changed.

### S-01 Large records copied through queues at high rate (Medium)

- **Location:** `ModbusTask.c:335` (`xQueueOverwrite(motor_status, ...)` every 1 ms, 608 B); `ControlTask.c:1200` (`telemetry`, 1 728 B, twice per 10 ms); consumers `InputHandlerTask.c:148-149` (every 10 ms), `HeartbeatTask.c` (100 ms), `PiCommunicationTask.c:291-309` (50 Hz), `FaultDiagnosticsTask.c`.
- **Problem:** FreeRTOS copies queue items inside `taskENTER_CRITICAL` (on ESP-IDF a spinlock with interrupts masked on the calling core). That is about 0.6 MB/s on core 1 for `motor_status` alone plus ~0.35 MB/s of telemetry copies, each copy masking interrupts for a few µs. `Telemetry` embeds the complete first-fault snapshot (1.35 kB), which most consumers never read; InputHandlerTask copies all of it every 10 ms only to choose lamp colours. `PiCommunicationTask` puts a 1.7 kB `Telemetry` on its stack in two more places (`:126`, `:168`).
- **Proposal:** Measure first (cycle counter around copies, `vTaskGetRunTimeStats`, worst-case jitter already in telemetry). If confirmed, split into (a) a small runtime snapshot (state, fault, mode, key flags, < 128 B) for lamps and control consumers, (b) the full diagnostic record built on request, and (c) publish `motor_status` on change or at 100 Hz instead of 1 kHz.
- **Justification:** FreeRTOS guidance: keep queue items small or pass ownership explicitly; determinism over convenience.
- **Risk class:** Medium (suspected jitter). **Impact:** none functionally; **changes task timing → needs approval and hardware timing measurement.**

### S-02 NVS flash writes stall core-1 control tasks (Medium)

- **Location:** `FanCalibration.c:277-280` (`nvs_set_blob` + `nvs_commit`, called from PiCommunicationTask on core 0); OTA writes.
- **Problem:** ESP-IDF disables the flash cache on **both** cores during flash erase/write. The GPTimer ISR is cache-safe (`CONFIG_GPTIMER_ISR_CACHE_SAFE=y`), but ControlTask and ModbusTask run from flash and stall. A sector erase can take tens of milliseconds; with `CONTROL_CLOCK_MISSED_TICKS_ALLOWED = 1` this can latch CONTROL_OVERRUN or CLOCK_TIMEOUT. The calibration gate only permits commits in READY with the drive stopped, so the result is a nuisance fault, not a hazard.
- **Proposal:** Confirm on hardware (commit a calibration table while watching `missed_deadlines`). If confirmed, either accept and document, or suspend timing supervision explicitly while the gate is held in READY (needs approval), or perform the write in a dedicated maintenance state.
- **Risk class:** Medium. **Impact:** availability only.

### S-03 Pitot zero offset captured at every boot without a stationary check (Medium)

- **Location:** `PressureSensors.c:235-241`.
- **Problem:** The first 200 valid reads after boot define the zero offset. If the ESP32 resets (watchdog, brown-out, OTA) while the fan is still coasting, the offset absorbs real dynamic pressure and all later airspeed values are biased low, which in AUTO drives the fan faster than requested (bounded by `MAX_SETPOINT` and `MANUAL_MAX_HZ`).
- **Proposal:** Accept the boot zero only when the V20 reports ~0 Hz, or reject an offset outside a plausibility band and keep the sensor in CALIBRATING with a diagnostic. Alternatively store a verified offset in NVS.
- **Risk class:** Medium (correctness of control feedback). **Impact:** changes sensor start-up behaviour → **needs approval**.

### S-04 Pitot filter cutoff changeable during RUNNING (Medium, safety-related design)

- **Location:** `PiCommunicationTask.c:178-187` → `SensorLib_SetFilter()` (`PressureSensors.c:105`).
- **Problem:** The HMI command `FILTER` bypasses the ControlTask command queue and the state machine, and changes the low-pass filter of the control feedback signal at any moment, including in AUTO RUNNING. A lower cutoff adds phase lag to the loop that the PI design (`FrequencyModel_Design`) does not account for. The setter is thread-safe; the concern is the control-engineering effect.
- **Proposal:** Either accept FILTER only outside STARTING/RUNNING/STOP (like `MODE`), or route it through ControlTask and apply it only when stopped. Document the decision.
- **Risk class:** Medium. **Impact:** changes accepted command behaviour → **needs approval**.

### S-05 READY does not react to STOP like STOPPED_PREPARE does (Low, question)

- **Location:** `StateMachine.c:380-390` versus `:367-379`.
- **Observation:** In STOPPED_PREPARE a STOP or open stop circuit returns to WAIT and clears `reset_accepted`. In READY nothing happens; the machine stays READY. This is safe because the DO1 permissive requires `stop_ok` (`:416-420`) and START requires `stop_ok`, but the behaviour is asymmetric and not documented.
- **Proposal:** Decide the intended behaviour and document it; no change without approval.

### S-06 `MotorStatus.tick` is a publication time, not a measurement time (Low)

- **Location:** `V20Modbus.c:1513` (`.tick = recent ? xTaskGetTickCount() : 0`); consumers `ControlTask.c:472`, `:709`, `:750`, `:782`; `PiCommunicationTask.c:132`.
- **Problem:** Each 1 ms snapshot gets the current tick if the status is younger than 600 ms. Consumers then apply a second freshness window to that tick. The combined check is conservative, but the field name suggests measurement time, which contradicts the rule "reading a value must not refresh its timestamp". `ControlTask.c:472` and `PiCommunicationTask.c:132` use `SENSOR_TIMEOUT_MS` (Pitot timeout) for drive status, the other places use `MOTOR_STATUS_TIMEOUT_MS`.
- **Proposal:** Publish `status_age_ms` or the acquisition timestamp, apply one freshness rule with one constant.
- **Risk class:** Low. **Impact:** none if done carefully; touches drive-feedback gating → approval.

### S-07 Unbounded mutex wait in the 10 ms InputHandlerTask (Low)

- **Location:** `DigitalOutputs.c:200` (`xSemaphoreTake(writer_lock, portMAX_DELAY)`).
- **Problem:** There is only one writer (InputHandlerTask), so the mutex is redundant. If it were ever taken elsewhere, the safety-snapshot publisher would block indefinitely (the task watchdog would then reset the chip after 3 s).
- **Proposal:** Remove the mutex (single-writer ownership documented) or use a bounded timeout that reports an unhealthy output. **Risk:** Low.

### S-08 50 Hz telemetry formatting into a 12 kB buffer (Low)

- **Location:** `PiCommunicationTask.c:312-...`.
- **Problem:** A long `snprintf` with many floats every 20 ms on core 0. Not on the control core, but it competes with InputHandlerTask (prio 5 > 2, so it is pre-empted) and the lwIP task. CPU share unknown.
- **Proposal:** Measure with run-time stats before changing; consider sending the full diagnostic block at a lower rate.

### S-09 Firmware verification coverage gaps (Low)

- The host suite runs only on Windows/MSVC; 7 cases depend on `<windows.h>`.
- `ESP32/tests/test_io_configuration.py` and `test_task_stack_budget.py` need a compile database and are not run in CI; `test_source_layout.py` and `test_acquisition_layout.py` pass locally but are not in CI either.
- No static analysis (clang-tidy, cppcheck) and no `-Werror` in the firmware build.
- **Proposal:** Add a Linux job for the portable cases and the Python checks; keep the Windows job.

### S-10 Overlapping fault-evidence mechanisms (Low, complexity)

`FaultRecorder` (32-byte ring, `FaultRecorder.h`), `FirstFaultSnapshot` inside every `Telemetry` (`TaskData.h:196`), a separate `FaultEvent history[8]` in `ControlContext`, the SafetyIO GPIO event ring and the DigitalOutputs event records all describe fault episodes. Each was added for a real diagnostic need, so nothing should be removed blindly. Proposal: document which one is authoritative for what, and keep the first-fault detail out of the 100 Hz telemetry path (see S-01).

### S-11 Pressure taps swept continuously, not acquired on request (Medium, requirement mismatch)

- **Location:** `SensorTask.c`, `PressureSensors.c:376-482`.
- **Observation:** The stated requirement is "airfoil pressure sensors are acquired on request". The firmware sweeps all 16 channels continuously (seven 10 ms phases per channel, ≈ 1.1 s per sweep) and publishes the latest value per channel; the HMI averages what it receives. There is no request message and no request identifier. The feature is currently disabled (`PRESSURE_TAPS_ENABLED=0`) and the ABP2 address conflicts with the Pitot unless a different part is ordered (compile-time `#error` guards this).
- **Proposal:** Decide whether on-request acquisition (request queue + result with request ID, section 21.9 of the brief) is still wanted before the PCB is commissioned. The continuous sweep does not disturb the Pitot read (non-waiting bus access), so there is no urgency.

### S-12 Other suspected items (Low)

| ID | Location | Observation |
|---|---|---|
| S-12a | `SetpointCurve.h:27-31` | Curve state is `double`. The ESP32-S3 FPU is single precision, so every step uses software double arithmetic at 100 Hz. Likely acceptable (≈ tens of µs); justify or convert after measuring accuracy over a long segment |
| S-12b | `PiProtocol.c:66`, `ControlTask.c:488` | Operating mode travels as `float` in `PiCommand.values[0]` and is cast back. Safe because the parser only produces 0 or 1, but type-unsafe |
| S-12c | `PiProtocol.c:85`, `:96`; `PiCommunicationTask.c:159`, `:180`; `PressureSensors.c:107` | SETPOINT and FILTER ranges are validated three times with literal limits (`1000`, `0.1f`, `10.0f`) |
| S-12d | `ControlTask.c:473`, `PiCommunicationTask.c:133`, `TorqueModel.c:219`, `FrequencyModel.c:77` | Literal `0.2f` Hz "stopped" and tracking tolerances, unrelated to `STOP_CONFIRM_HZ` (0.1 Hz). Partly resolved: the frequency tracking tolerance was removed with conditional integration (Simulink alignment); `TorqueModel.c` and the stopped tolerances still use literals |
| S-12e | `FanCalibration.c:122-141` | Gate acquisition polls 20 × 5 ms; acceptable but undocumented timing |
| S-12f | `HMI/main.py:411-413` | HMI refuses remote STOP ("exclusively the physical pushbutton") while the firmware accepts `STOP` and treats it as safe. A remote STOP only ever reduces energy; consider allowing it |
| S-12g | `InputHandlerTask.c:148-150` | Lamp colours come from `telemetry` without an age check; if ControlTask stalls the lamps keep the last state (DO1 is unaffected because it checks `motor_requests` age) |

---

## 6. Safety-related observations

No safety behaviour may change without explicit approval. These items are for Robbe's decision.

### SA-01 `main` builds a commissioned firmware (High)

- **Location:** `AppConfig.h:571` `SAFETY_IO_COMMISSIONED 1`, `:578` `V20_RUN_COMMISSIONED 1`, `:584` `V20_FAULT_ACK_VERIFIED 1`, `:278` `FREQUENCY_MODEL_VALIDATED 1`, `:281` `FREQUENCY_MODEL_COMMISSIONED 1` while `:266` `FREQUENCY_MODEL_GAIN_MPS_PER_HZ 0.0f`; input polarities `:497`ff marked "Provisional observed".
- **Problem:** The comments say "Bench release requested by operator, motor disconnected (2026-11-08). Physical installation validation remains outstanding." Anyone who builds and flashes `main` gets a firmware that permits RUN. The frequency-model flags claim "validated/commissioned" for a model with gain 0 (AUTO is still blocked by the gain check, so the flags are only misleading).
- **Proposal (needs approval):** Keep the safe defaults (0) in `AppConfig.h` and add a separate PlatformIO environment, e.g. `[env:waveshare_s3_bench]`, that sets the bench overrides through `build_flags`. Set `FREQUENCY_MODEL_VALIDATED/COMMISSIONED` to 0 until identification is done.
- **Impact:** A default build would no longer allow RUN until the bench environment is chosen explicitly. That is a behaviour change of the delivered binary, which is why it is a decision.
- **Update (gain scheduling):** the `FREQUENCY_MODEL_*` flags and constants no longer exist. Frequency AUTO is now gated by the commissioning record stored with the gain schedule in NVS (bound to its CRC, cleared by every upload), see `docs/control/GAIN-SCHEDULING.md`. The safety and V20 flags above are unchanged and still need this decision.

### SA-02 Positive findings (keep)

| Mechanism | Location | Assessment |
|---|---|---|
| START only from a debounced physical edge, sequence-numbered, newer than READY entry | `InputHandlerTask.c:83-95`, `ControlTask.c:459-475` | Correct; a stale or queued START cannot restart the fan |
| Remote START rejected at compile time and at runtime | `AppConfig.h` section 18, `PiCommunicationTask.c:152` | Correct |
| INIT always faults with STARTUP_RESET_REQUIRED; RESET never starts | `StateMachine.c:342-347` | Correct; matches "never auto-restart" |
| E-stop, relay and STOP latched in ISR; latches cleared only by acknowledged RESET with healthy levels | `SafetyIO.c:119-155`, `:263-280` | Correct; generation counter prevents an edge during acknowledgement from being lost |
| Independent safety evaluation in ModbusTask before any RUN telegram | `ModbusTask.c:263-268` | Good redundancy; do not remove |
| DO1 requires fresh motor request, permissive, commissioned I/O and live `SafetyIO_Inhibited()` | `InputHandlerTask.c:142-143`, `DigitalOutputs.c:213` | Good redundancy; do not remove |
| Command queue cleared and STOP requested on every connect/disconnect | `PiCommunicationTask.c:74-79`, `:253-254` | Correct |
| Timestamp ordering checks fail closed on future timestamps | `SafetyTime.h` | Correct |
| Compile-time validation of polarities, addresses, OTA prerequisites | `AppConfig.h` section 18, `DigitalOutputs.c:37-56` | Good practice |

### SA-03 Items that need hardware validation regardless of software changes

- Relay 11K3 contact state is not read back; the DO "acknowledgement" is an I2C write ACK only (documented in the code).
- **Safety change, owner decision 2026-12-09:** the DO acknowledgement interlock (fault 0303) is disabled with `OUTPUT_ACK_INTERLOCK_ENABLED 0` because shared-I2C interference caused nuisance trips while RUNNING. A failed DO expander is no longer detected by software; software may believe DO1 is off while relay 11K3 still enables the V20, and only the hardware E-stop chain protects then. DO writes, the immediate DO1 de-energise, the first-initialization requirement and the output diagnostics are unchanged. Root-cause the I2C interference (wiring, shielding, pull-ups) and re-enable the interlock afterwards. Details: `docs/FAULT_INTERLOCK_DIAGNOSTICS.md`.
- OFF2 through DO1 is not a certified STO; the hardwired E-stop remains authoritative.
- Input polarities are "provisional observed".
- V20 watchdog parameter P2014 mapping to register 40001 is unconfirmed (`V20_WATCHDOG_REGISTER_MAPPING_CONFIRMED 0`).

---

## 7. Consistency and maintainability

### M-01 `_ms` means both milliseconds and metres per second (Medium)

| Meaning | Examples |
|---|---|
| milliseconds | `now_ms`, `entered_ms`, `INPUT_TIMEOUT_MS`, `timestamp_ms` (HMI) |
| metres per second | `TorqueDesignInput.disturbance_ms`, `.error_ms`, `.nominal_airspeed_ms` (`TorqueModel.h:27-28`), `DISTURBANCE_AMPLITUDE_MS`, `ALLOWABLE_ERROR_MS` (`AppConfig.h`), `PitotDiagnostics.pitot_airspeed_ms` (`PressureSensors.h:155`), HMI `airspeed_ms`, `max_airspeed_ms`, `flow_mean_ms`, `std_ms` |
| m/s² | `reference_accel_ms2` (`TorqueModel.h:42`), `trend_ms2` (HMI config) |
| correct | `FREQUENCY_MODEL_GAIN_MPS_PER_HZ`, `SETPOINT_MAX_ACCELERATION_MPS2`, `SetpointCurve_Init(..., initial_mps, ...)` |

`HMI/main.py:106-108` builds a dictionary with both `timestamp_ms` (milliseconds) and `airspeed_ms` (m/s). This ambiguity is a real error source. **Proposal:** `_mps` for velocity everywhere internally. Wire fields (`airspeed_ms` in TCP telemetry, JSON, CSV exports) stay unchanged until Robbe decides on a protocol version (decision D-4 in section 18).

### M-02 Non-English identifiers (Low)

`Regelaar` module and type family (`Regelaar.h/.c`, `RegelaarParameters`, `REGELAAR_PI`), `LUCHTSNELHEID_NOM`, `FREQUENTIE_NOM`. Proposal: `PidController`, `NOMINAL_AIRSPEED_MPS`; remove the unused `FREQUENTIE_NOM`.

### M-03 Module prefixes that do not match the module (Low)

| Current | File | Proposal |
|---|---|---|
| `SensorLib_*` | `PressureSensors.h/.c` | `PressureSensors_*` or split into `PitotSensor_*` and `PressureTaps_*` |
| `Simulation_SetOutput` | `PressureSensors.c:128` | `PitotSensor_SimulationSetDrive` |
| `ModbusTask_Init` (a query, not an initializer) | `ModbusTask.c:90` | `ModbusTask_IsReady` |
| `StatusOutput_Get` vs `StatusIndicators_Get` | two headers for one concern | Merge into `StatusIndicators` |
| `handle_ButtonEventGroup` etc. | `ApplicationTasks.h:51-53` | `buttonEvents`/`button_events` per standard |

### M-04 Type and enum naming (Low)

- `SystemState_t`, `FaultReason_t` use `_t` (reserved by POSIX); all other types do not. Proposal: `MachineState`, `FaultReason`.
- Unprefixed enum constants: `SAFETY_SNAPSHOT_INVALID` … `CONTACTOR_FEEDBACK_UNHEALTHY` (`StateMachine.h:59-68`, should be `INTERLOCK_*`), `PH_IDLE` (`V20Modbus.c:78`), `MODE_AUTO`, `CMD_*`.
- Struct members declared in comma lists of 5 to 10 booleans (`TaskData.h:140-146`) hide which group a flag belongs to.

### M-05 Several representations of the same state (Medium)

- `MotorStatus` has `ready`, `ok`, `communication_ok`, `status_healthy`, `status_valid`, `operational_ready`, `run_authorized`, `drive_fault_free` and 30 more booleans (`TaskData.h:136-166`). `ReadyDiagnostics` (`TaskData.h:222-246`) copies most of them again under other names (`v20_ready`, `drive_communication_ok`, `modbus_response_received`), and `Telemetry` adds `motor_ok`, `sensor_ok` and `ready_diag.sensor_ok`.
- `MachineInputs` (`StateMachine.h:108-128`) has `drive_ok`, `drive_ready`, `drive_fault_free`, `drive_fault`, `v20_status_healthy`, `drive_communication_ok`, `v20_response_received`.
- The project brief asks to separate communication success, measurement validity, device availability, machine readiness and hardware fault. The firmware already distinguishes them (good), but under inconsistent names. **Proposal:** one documented vocabulary (`*_comm_ok`, `*_valid`, `*_fresh`, `*_ready`, `*_fault`) and a single diagnostic struct for the HMI; keep every independent predicate the state machine uses (section 9).

### M-06 Global state (Low)

Eight queue handles, four event groups, six task handles and two `volatile` flags are global (`TaskData.h:280-284`, `ApplicationTasks.h:51-58`). `ApplicationTasks.c:40` labels them "File-local variables" although they are not `static`. Proposal: `TaskQueues.h/.c` with `static` handles created with `xQueueCreateStatic`, accessor functions or a const struct of handles, one creation-verification function (section 21 of the brief). See REFACTORING_PLAN P3-02.

### M-07 Header layout (Cosmetic)

Types declared after function declarations (`PressureSensors.h:150`, `I2CBus.h` `I2CTransactionEvent`, `SafetyIO.h` `SafetyGPIOEvent`), banner sections repeated with different titles, and `extern "C"` guards in only one header although the firmware is pure C.

### M-08 Mixed time bases (Low)

| Representation | Source | Used for |
|---|---|---|
| `TickType_t` | `xTaskGetTickCount()` | Pitot, motor request/status, Pi heartbeat, taps |
| `uint32_t` ms named `tick_ms` | `esp_timer_get_time()/1000` | `SafetySnapshot.tick_ms`, state machine `now_ms`, `entered_ms` |
| `uint32_t` ms from ticks | `xTaskGetTickCount()*portTICK_PERIOD_MS` | HeartbeatTask `now_ms`, `FirstFaultSnapshot.pi_last_message_ms` |
| `uint64_t` µs | `esp_timer_get_time()` cast | `SafetySnapshot.timestamp_us`, DO events |
| `int64_t` µs | `esp_timer_get_time()` | ModbusTask, V20Modbus, ControlTask timing |

Each is internally consistent and wrap-safe where checked, except D-01. Proposal: two time bases only (FreeRTOS ticks for inter-task freshness, `int64_t` µs from `esp_timer` for timing measurements), and rename `tick_ms` to `timestamp_ms`.

### M-09 Event-group sprawl (Low)

Four event groups carry six used bits. `handle_SystemEventGroup` is dead (D-08) and the START/RESET bits are redundant (D-03). Proposal: one `ControlEvents` group (STOP request, STOP button) and one `InitReady` group.

### M-10 Python style (Low)

`desktop.py` is 2 383 lines in one module. Ruff reports 280 `E702` (statements separated by `;`) and 107 `E701` (one-line compound statements), mainly in `desktop.py`, `native_*.py` and `backend/fan_calibration.py`. Seventeen `B023` reports are false positives (lambdas evaluated inside the loop). `backend/fan_calibration.py:162` uses `for self.index, self.target in ...` (legal but surprising).

### M-11 Values defined on both the ESP32 and the HMI (Medium)

| Parameter | Firmware | HMI |
|---|---|---|
| Max airspeed 40 m/s | `MAX_SETPOINT` (`AppConfig.h`) | `config.json` `max_airspeed_ms` |
| Max frequency 50 Hz | `MANUAL_MAX_HZ` | `max_manual_frequency_hz` |
| Min manual frequency 10 Hz | not enforced in firmware | `min_manual_frequency_hz` |
| Air density 1.225 | `AIR_DENSITY` | `air_density` |
| Pitot filter 1.59 Hz (τ 0.1 s) | `PITOT_FILTER_HZ` | `filter_cutoff_hz` |
| ESP32 IP / port | `ETH_STATIC_IP`, `PI_TCP_PORT` | `esp32_host`, `esp32_port` |
| Stopped threshold 0.2 Hz | literal in firmware | literal in HMI calibration |
| Simulation constants | MATLAB scripts (`Ts = 0.005`) | n/a; firmware runs at 0.01 s |

Some duplication across devices is unavoidable. Proposal: the ESP32 reports its limits in telemetry, and the HMI checks them at connect and refuses a mismatch, so the firmware stays the authority.

---

## 8. Data-type review

| Area | Current | Assessment | Proposal |
|---|---|---|---|
| Modbus registers | `uint16_t` (`status_word`, `control_word_*`, `reference_value`) | Correct | Keep |
| DI raw levels | `uint32_t raw_levels` with 8 bits used | Acceptable (atomic, room for growth) | Keep, document width |
| DO image | `uint8_t` | Correct | Keep |
| Booleans | `bool` everywhere | Correct; no integer booleans found in C | Keep |
| Machine state | `typedef enum SystemState_t` | Strongly typed enough for C | Rename only (M-04) |
| Fault/interlock masks | `uint32_t` built from enum values | Correct | Keep; enum type for single values |
| `PiCommand.values[3]` carrying a mode | `float` | Type-unsafe (S-12b) | Tagged struct or union per command |
| FreeRTOS ticks | `TickType_t` with wrap-safe subtraction | Correct | Keep |
| Millisecond timestamps | `uint32_t` from `esp_timer` | Wrap-safe in subtraction; unsafe when widened (D-01) | Use `int64_t` µs where compared with the driver |
| Counters | `uint32_t` | Wrap after years at 1 kHz; acceptable for diagnostics | Keep, document |
| Loop indices | `unsigned`, `int`, occasionally `size_t` | Mixed | `size_t` for array indices, `uint32_t` for counters |
| `unsigned control_type`, `unsigned history_count` | `TaskData.h:180`, `:216` | Plain `unsigned` | `uint8_t`/`uint32_t` or the enum type |
| Physical measurements | `float` | Correct (FPU single precision) | Keep |
| `SetpointCurve` state | `double` | Questionable on ESP32-S3 (S-12a) | Measure, then decide |
| `zero_sum` | `double` (`PressureSensors.c:44`) | Justified (200-sample accumulation) | Keep, comment why |
| Float literals | Mostly `f` suffix; some `100 *` integer literals mixed with float (`ControlTask.c:817`, `:838`) | Implicit conversions | `100.0f` |
| `int` for GPIO numbers and active levels (`-1` sentinel) | `AppConfig.h`, `SafetyIO.c` | Matches ESP-IDF `gpio_num_t` usage | Keep |

GCC `-Wconversion` on the host stubs reports only a handful of `uint32_t → float` conversions in averaging code (`PressureSensors.c:249-250`, `FanCalibration.c:253-264`). They are benign at the values involved but should carry explicit casts.

---

## 9. FreeRTOS and concurrency review

| Topic | Finding | Assessment |
|---|---|---|
| Priorities | ModbusTask 6 > ControlTask 4 on core 1; InputHandler 5 > Sensor 3 > Pi 2 > others 1 on core 0 | Coherent and documented in `ESP32/README.md`. ModbusTask above ControlTask is deliberate (1 ms UART service, ≤ 5 ms budget enforced) |
| Periods | Control 10 ms via GPTimer notification; Modbus 1 ms `vTaskDelayUntil` with slot skipping; InputHandler 10 ms `vTaskDelayUntil` (literal `10`, `InputHandlerTask.c:183`) | Good. Replace the literal with a named constant |
| Core affinity | Control and Modbus pinned to core 1; everything else core 0 | Good isolation; lwIP and flash operations still affect core 1 (S-02) |
| Stacks | 3 072 to 8 192 B; heap canary + watchpoint enabled; 5 s high-water report | Good; ModbusTask missing from report (D-09a) |
| Queues | 8 queues, all created and checked before tasks start | Good. Dynamic allocation; static allocation would remove the heap dependency |
| Mutexes | I2C bus mutex (justified); DO writer mutex (redundant, S-07) | |
| Spinlocks | Short critical sections around scalar copies; ISR-safe variants in ISR | Good. Telemetry/MotorStatus copies inside queue critical sections are not short (S-01) |
| Event groups | Four groups, two partly dead (M-09) | Simplify |
| Watchdog | TWDT 3 s with panic; Control, Modbus and InputHandler subscribed | Good. Pi, Sensor, Heartbeat, FaultDiag are not subscribed; acceptable because they are not safety-relevant, but should be documented |
| Blocking | Pi `recv` with 10 ms timeout, `send` bounded to 100 ms; DO writer `portMAX_DELAY` (S-07); OTA task waits `portMAX_DELAY` for the Pi-ready bit (acceptable, non-safety) | Mostly bounded |
| Busy waiting | None found in tasks; FanCalibration gate polls with `vTaskDelay` | OK |
| Race conditions | Producers on core 0 publish while ControlTask reads on core 1; ControlTask reads the clock **after** the queue reads to avoid negative ages (`ControlTask.c:384-389`, `:430-434`) | Handled deliberately |
| Priority inversion | I2C mutex has priority inheritance; Pitot never waits | OK |
| Initialization | Ready bits + 15 s deadline; queues and event groups exist before any task; INIT requires RESET | Good |

### Evaluation of the queue-based architecture requested in section 21 of the brief

Most of what section 21 asks for already exists: one-element latest-value queues with `xQueueOverwrite`/`xQueuePeek` for safety snapshot, motor request, motor status, Pitot sample, taps, heartbeat and telemetry, a FIFO for HMI commands with an explicit reject policy, STOP independent of queue space, and an ISR latch path for the E-stop that does not depend on any queue.

Converting the remaining spinlock-protected module state to queues would **not** be an improvement:

- The SafetyIO latches must be set from an ISR and read by several tasks with a guaranteed result; a queue adds a failure mode (full/empty) to a safety signal.
- The ModbusTask mailbox implements request/acknowledge with epoch and timestamp correlation. Replacing it with two queues adds a hop and loses the atomic "arm only if feedback still fresh" check.
- Diagnostic counters guarded by spinlocks are cheaper and simpler than queues.

What is worth doing (Phase 3, each item separately approved):

1. Centralize queue declarations, lengths and creation in `TaskQueues.h/.c`, make handles `static`, use `xQueueCreateStatic`, and expose one verification function. `TaskMessages.h` would replace the message types now in `TaskData.h`. No duplicate registry.
2. Split `Telemetry` (S-01) and reduce `motor_status` publication rate after measurement.
3. Remove dead event bits and merge event groups (M-09).
4. Give every latest-value message an explicit acquisition timestamp and validity flag with one freshness helper (S-06).
5. If on-request tap acquisition is wanted (S-11): one request FIFO and one result queue with request IDs.

---

## 10. State machine and safety architecture

| Check | Result |
|---|---|
| Transitions explicit | Yes, in one `switch` plus a priority-ordered fault block (`StateMachine.c:248-421`) |
| Invalid states | `default:` → FAULT_INTERNAL |
| Initialization before operation | INIT always faults; RESET required; task barrier with deadline |
| Safety conditions cannot be bypassed | E-stop has highest priority and returns early; ModbusTask and DO writer re-check safety independently |
| Reset deterministic | Reset accepted on release of a debounced press, only with healthy, fresh inputs; reset window 5 s |
| Communication failure | Pi heartbeat loss → PI_CONNECTION fault; Modbus loss → MODBUS fault; drive fault bit → VFD |
| Stale sensor data | Pitot rejected after 150 ms or on diagnostic status; only required in AUTO |
| Unintended VFD enable | DO1 needs fresh request + permissive + commissioned + live inputs; RUN telegram needs arm with matching epoch + fresh request + safety |
| Duplicate state variables | `Telemetry.running`, `.reset_required`, `.reason` are derived each cycle from `machine.state` (acceptable as published copies). `StateMachine.permissive` is the single source for DO1. `last_fault` vs `fault` are distinct by design |
| Contradictory variables | None found. `interlock_decision_valid` reset rules are subtle but tested |

Redundant safety checks that look duplicated but are **independent** and must stay: `safety_healthy()` in the state machine, the `safe` expression in `ModbusTask.c:263`, `SafetyIO_Inhibited()` in `DigitalOutputs_Set`, and the RUN gating inside `V20Modbus_Service`.

---

## 11. Communication review

| Interface | Timeouts | Retries | Freshness | Status vs validity separation | Notes |
|---|---|---|---|---|---|
| I2C | Sensor 2 ms + 1 tick, DO 10 ms | One retry only for a fast NACK on a sensor read | Pitot from last valid read | `I2CBusResult` (comm) separate from `PitotAcquisitionResult` (measurement) and `PitotRejectReason` (usability) | Well structured; per-address diagnostics |
| Modbus RTU | 80 ms response, 2× quarantine for late replies, 1.75 ms silence | Bounded read-back recovery of an unacknowledged write | Status 600 ms | `communication_ok`, `status_valid`, `drive_fault_free`, `operational_ready` kept separate | Register addresses documented in code comments (40100/40110/40001/40016); verify against V20 manual on commissioning |
| ESP32 ↔ Pi (TCP text) | Heartbeat 2 s, recv 10 ms, reply 100 ms | Client reconnects | `pi_heartbeat` age + disconnect sequence | Link, TCP, heartbeat separated | Single client; line-based; 96-character command limit |
| Backend ↔ UI | HTTP on localhost:8000; WebSocket 10 Hz | UI polls | `fresh` flag from client | n/a | Backend bound to 127.0.0.1 (good) |

---

## 12. Error handling and diagnostics

| Layer | Current mechanism | Assessment |
|---|---|---|
| ESP-IDF calls at start-up | `ESP_ERROR_CHECK` → abort → reboot | Acceptable: reboot lands in INIT/FAULT, RESET required |
| ESP-IDF calls at runtime | Mostly checked and mapped to module results; `HeartbeatTask` disables the LED on error | Good |
| Drivers | `bool` + result enum (`I2CBusResult`, `V20CommError`, `PitotAcquisitionResult`) | Good pattern; standardize names |
| Machine | `FaultReason_t` with registry codes (`FaultCodeRegistry.h`) shared with the HMI through `fault_codes.json` (generated by `tests/generate_fault_codes.py`) | Good single source; keep |
| Logging | `ESP_LOGx`, tags as string literals repeated (`"Control"`, `"Startup"`, `"ApplicationTasks"`) | Standardize to one `static const char *TAG` per file; no logging in 1 kHz/100 Hz paths except rate-limited |
| HMI | `ValueError` → HTTP 400; `OSError` → 503; root logger in 6 places | Use module loggers |

Severity levels (informational, warning, recoverable error, communication failure, hardware fault, safety-critical fault) are defined in CODING_STANDARD.md section 12.

---

## 13. Repository content and hygiene

| Item | Size / count | Problem |
|---|---|---|
| `output/` | 188 MB, ~2 300 files | Build trees (`.pio/` with 1 818 files), `.exe`, `.obj`, 57 tracked `.log` files despite `.gitignore`, LaTeX build files, a stale firmware snapshot (`presentation-2026-11-08/reproduction/firmware_snapshot/`), one-off source-patching scripts |
| `.codex-attachments/` | 15 MB | A video and an image committed in `4a62103` |
| Two copies of the 2026-11-08 presentation | `output/presentation-2026-11-08`, `output/Wind_Tunnel_Progress_2026-11-08` | Duplicates |
| `.git` | 74 MB | Will keep growing with binaries; history is not rewritten (no force push) |

---

## 14. Archive candidates

Nothing was moved in Phase 1. "Archive" means `git mv` into `archive/` with an inventory entry in `archive/README.md`. "Untrack" means remove from Git (history keeps it) and add to `.gitignore`. Every item needs Robbe's approval (decision D-6).

| # | Current location | Purpose | Evidence it is not used by active software | Proposed action | Proposed location |
|---|---|---|---|---|---|
| A-01 | `ESP32/tools/pi_client.py` | Early TCP bench client | Sends `START` (rejected by firmware since remote START was prohibited); setpoint range 0..30 m/s differs from firmware 40; no references | Archive | `archive/tools/pi_client.py` |
| A-02 | `simulation/windtunnel_torque_model.m` and `Simulation/*.m` | MATLAB torque-PID design and Simulink build | Not used by firmware or HMI; `Ts = 0.005` s versus firmware 0.01 s; same model in both folders | Keep one current set in `simulation/` (fix D-04); archive the superseded file. **Robbe must say which is current** | `archive/simulation/` |
| A-03 | `output/V20_Diagnostics/` (source, `components/mbdiag`, vendored `esp-modbus`) | Stand-alone V20 Modbus diagnostic firmware | Separate PlatformIO project, not part of the production build. Still used: changed on 2026-12-08 | **Keep as a commissioning tool**, move source to `tools/v20_modbus_diagnostics/`; untrack its `.pio/` tree, `test-output/` binaries and `waveshare-demo.zip` | `tools/v20_modbus_diagnostics/` |
| A-04 | `output/i2c-monitor-ui/Monitor.ps1`, `output/v20-monitor-ui/Monitor.ps1` | Serial monitor helpers | Diagnostic tools, recently used | Keep; move | `tools/monitor/` |
| A-05 | `output/implement_*.py`, `instrument_v20.py`, `update_tests.py`, `update_docs.py`, `finalize_audit.py`, `layout_fix.py`, `normalize_docs.py`, `fix_doc_encoding.py`, `bench_correction.py`, `bench_release.py`, `recovery_edges.py`, `stopped_ack_gate.py`, `add_sim_test.py`, `simulation_inputs.py`, `operation_feedback.py`, `model_diagnostics.py`, `init_and_telemetry.py` (17 files) | One-off scripts that rewrote firmware sources by string replacement | Already applied; re-running them would corrupt current sources; no references | Archive (history value only) | `archive/tools/source_patch_scripts/` |
| A-06 | `output/v20_audit_probe.c` (+ `.cmd`, `.exe`, `.obj`) | One-off Modbus audit probe | No references | Archive `.c`/`.cmd`; untrack binaries | `archive/experiments/v20_audit_probe/` |
| A-07 | `output/v20-audit-io/`, `output/v20-final-io/` | Generated config variants for compile tests | Generated artefacts | Untrack | — |
| A-08 | `output/*.log`, `output/*.obj`, `output/StateMachine.obj`, `output/V20Modbus.obj` | Build and test logs | Already ignored by `.gitignore` but tracked | Untrack | — |
| A-09 | `output/presentation-2026-11-08/`, `output/Wind_Tunnel_Progress_2026-11-08/` | Presentation sources, plots, reproduction scripts, **stale firmware snapshot** | Not software of the tunnel; the snapshot is an old copy of `ESP32/src` that can be mistaken for current code | Keep one presentation set outside the active tree; archive the reproduction scripts; delete the firmware snapshot from the active tree | `docs/presentations/2026-11-08/` and `archive/experiments/controller_comparison/` |
| A-10 | `output/waveforms-20261204/` | Measured RS-485 waveform analysis | Measurement record | Keep as record | `docs/records/2026-12-04-waveforms/` |
| A-11 | `output/audit_update.md`, `output/communication-*.log` | Audit notes | Historical | Archive the `.md`; untrack logs | `docs/archive/` |
| A-12 | `.codex-attachments/` | Video and photo attachments | Not referenced | Untrack, or move to `docs/media/` if they document a test | — |
| A-13 | `HMI/HANDLEIDING-NEDERLANDS.md` | Arduino Uno-era manual | Marked obsolete in `docs/README.md` | Move to existing `docs/archive/` | `docs/archive/` |
| A-14 | `HMI/main.py:659-662` exit-hmi `pkill chromium` | Kiosk-era behaviour | Native UI does not use Chromium | Remove or replace with native-UI exit after checking `desktop.py` usage | — |
| A-15 | `HMI/backend/simulator.py`, `ESP32/src/V20Simulation.c` | Simulation mode | **Used** (simulation build, tests) | Keep | — |

Production builds cannot pick up `archive/`: PlatformIO only compiles `ESP32/src` (listed explicitly in `ESP32/src/CMakeLists.txt`), and the HMI is started from `HMI/` with explicit imports. Ruff and clang-format configurations proposed in Phase 2 will exclude `archive/`.

---

## 15. Tooling evaluation

| Tool | Useful? | Proposal |
|---|---|---|
| Compiler warnings | Yes. Code is clean at `-Wall -Wextra` | Add `-Werror` for project sources only after one clean PlatformIO build; add `-Wshadow -Wdouble-promotion -Wformat=2` gradually |
| ClangFormat | Yes | Config added in this branch (matches existing style; ~6 % of lines would change). Not applied yet |
| Clang-Tidy | Yes, with a narrow check set (bugprone, cert, readability-identifier-naming report-only) | Config added; run in CI as advisory first |
| Cppcheck | Yes (MISRA addon optional, advisory) | Add to CI in Phase 2 as advisory |
| Ruff (lint) | Yes | Config added for `HMI/`; real findings are few |
| Ruff format | Large churn (43 files) | Decision D-5 |
| Python type checking (mypy/pyright) | Moderate value; Pydantic models already validate input | Optional, backend only |
| Existing tests | Strong | Fix CI (D-02), add Linux job (S-09) |

---

## 16. Recommended improvements (summary)

Ordered by value and risk. Details, commits and verification are in [REFACTORING_PLAN.md](REFACTORING_PLAN.md).

1. Fix CI (D-02). No production impact.
2. Decide SA-01 (bench build environment). Safety configuration.
3. Repository clean-up and archive (sections 13 and 14).
4. Low-risk standardization: unused items, magic numbers, documentation, naming within modules (no wire or behaviour changes).
5. D-01 timebase fix and D-05 pin derivation (behaviour-neutral, approval needed because they touch safety paths).
6. Measurements on hardware for S-01, S-02, S-08, then the telemetry split.
7. Decisions S-03, S-04, S-05, S-11, M-01 wire naming.

---

## 17. What was deliberately not changed

- No production source, header, configuration, build file or test was modified in Phase 1.
- No pin, timing, priority, protocol, register, state transition or commissioning flag was changed.
- No firmware was built for or flashed to hardware; no hardware was operated.
- The uncommitted work on Robbe's laptop was not touched.

---

## 18. Decisions needed from Robbe before Phase 2

| # | Decision | Recommendation |
|---|---|---|
| D-1 | Naming style for C variables and functions. Project instructions say camelCase; the codebase is ~95 % `snake_case` variables and `Module_PascalCase` functions | Keep the existing style (documented in CODING_STANDARD.md). Converting would rename several thousand identifiers and the HMI telemetry mapping |
| D-2 | SA-01: move bench commissioning overrides into a separate PlatformIO environment and make `main` default to uncommissioned | Yes |
| D-3 | Approve the Phase 2 low-risk list in REFACTORING_PLAN.md (P2-01 to P2-12) | Yes |
| D-4 | Velocity unit suffix: `_mps` internally now; change wire fields (`airspeed_ms` etc.) only with a protocol version bump | Internal now, wire later |
| D-5 | Python formatting: one dedicated `ruff format` commit, or format only files that are touched | One dedicated commit, after the CI fix |
| D-6 | Archive list in section 14, especially A-02 (which MATLAB set is current), A-03 (where the V20 diagnostic firmware lives) and A-09 (presentation material in or out of the repo) | As proposed |
| D-7 | S-04 FILTER while running, S-05 READY + STOP behaviour, S-12f remote STOP from HMI | Block FILTER while running; keep READY as is but document; allow remote STOP |
| D-8 | S-03 Pitot boot-zero plausibility | Accept zero only when V20 reports 0 Hz |
| D-9 | S-11 on-request tap acquisition before PCB commissioning | Decide before enabling taps |
| D-10 | Laptop work (0x0401 Pitot fix, 0x0303 DO1 ACK): commit to `main` first, then rebase `standardization` | Yes, before Phase 2 code changes |
