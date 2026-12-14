# Wind Tunnel Coding Standard

| Item | Value |
|---|---|
| Status | **Draft for approval** (Phase 1). Items marked *Decision D-n* follow the recommendation in [SOFTWARE_REVIEW.md](SOFTWARE_REVIEW.md) section 18 until Robbe decides otherwise |
| Applies to | All code in this repository except `archive/` and vendored third-party code |
| Audience | Human developers and AI coding agents. `CLAUDE.md` and `AGENTS.md` point here; this file is the single authority |

This standard codifies the conventions the codebase already mostly follows. Existing code is brought in line gradually, in small, separate commits (see [REFACTORING_PLAN.md](REFACTORING_PLAN.md)). Never mass-rename or reformat as part of a functional change.

References used pragmatically, without claiming compliance: C++ Core Guidelines (where applicable to C), MISRA C:2012 / MISRA C++:2023 principles, SEI CERT C, IEC 61508-3 software principles, ISO/IEC 25010, ESP-IDF and FreeRTOS guidance, PEP 8, Conventional Commits, Semantic Versioning.

---

## 1. Engineering priorities

In this order, never trading a higher one for a lower one:

1. Safety
2. Determinism
3. Correctness
4. Robustness
5. Maintainability
6. Modularity
7. Performance
8. UI appearance

Principles: consistency over preference, explicit over implicit, simple over clever, compile-time constants over runtime variables, one authoritative definition per value (single source of truth), composition over abstraction layers. Every change needs an engineering reason.

---

## 2. Non-negotiable rules

1. The ESP32 owns machine state and safety. The Raspberry Pi/HMI never drives a safety-critical output and can never START or RESET the machine.
2. Physical pin assignments exist **only** in `ESP32/include/MachinePins.h`. No GPIO number, DO bit or bus pin appears anywhere else, not even as an offset.
3. Machine parameters live in `ESP32/include/AppConfig.h`, grouped by subject, each with type, SI unit and classification comment.
4. Do not change tuned parameters, I/O assignments, task timing or priorities, communication protocols, register addresses or the safety chain without Robbe's explicit approval.
5. Never invent register addresses, pins, polarities or protocol details. Verify against the manufacturer documentation and cite it in a comment.
6. The state machine is explicit (INIT, WAIT, STOPPED_PREPARE, READY, STARTING, RUNNING, STOP, FAULT). The machine never restarts automatically. RESET is never START.
7. Do not remove a redundant-looking safety check unless it is proven not to be an independent check (see SOFTWARE_REVIEW.md section 10).
8. Never flash firmware or operate hardware from automation. A successful compile or host test is not a hardware validation.
9. Relay 11K3 / DO1 (the former V20 In1/OFF2 enable) is removed from the hardware (2026-12-14). The V20 is commanded over Modbus only; neither OFF1 nor OFF2 by control word is certified STO. Do not describe software or Modbus stopping as a safety function; the hardwired E-stop chain remains authoritative.

---

## 3. Languages and layout

| Language | Where | Standard |
|---|---|---|
| C (C11, GNU extensions allowed where ESP-IDF requires them) | `ESP32/src`, `ESP32/include`, `archive/tests/ESP32` | Sections 4 to 14 |
| Python 3.12 | `HMI/`, `archive/tests/**/*.py`, `tools/` | Section 15 |
| PowerShell / POSIX shell | `archive/tests/ESP32/run_host_tests.ps1`, `HMI/deploy/*.sh` | Section 16 |
| MATLAB | `simulation/` | Section 16 |

The firmware is C, not C++. Rules derived from C++ guidelines are applied in their C form (for example `const` correctness, no hidden ownership, no implicit narrowing).

---

## 4. C naming

*Decision D-1:* the project instructions mention camelCase. The codebase uses `snake_case` variables and `Module_PascalCase` functions almost everywhere, as do Robbe's own examples (`airspeed_mps`, `differential_pressure_pa`). The standard keeps the existing style to avoid renaming thousands of identifiers. If Robbe chooses camelCase, only this table changes.

| Element | Convention | Example |
|---|---|---|
| Files | `PascalCase.c` / `.h`, named after the module | `PressureSensors.c`, `ModbusTask.h` |
| Task entry functions | `PascalCaseTask` | `ControlTask`, `InputHandlerTask` |
| Public functions | `Module_VerbObject()` where `Module` equals the file name | `SafetyIO_Read()`, `ModbusTask_Arm()` |
| File-local (`static`) functions | `Module_VerbObject()` as well, or `PascalCase` verb phrase without prefix. Pick one per file; new files use the prefix | `Control_ReadInputs()` |
| Types (`struct`, `enum`, `typedef`) | `PascalCase`, no `_t` suffix (reserved by POSIX) | `PitotSample`, `MotorRequest`, `MachineState` |
| Struct members, local variables, parameters | `snake_case` with unit suffix where a physical quantity is involved | `pressure_pa`, `entered_us` |
| Module-level `static` variables | `snake_case`; no `g_` prefix needed because they are file-local | `mailbox_lock` |
| Global variables | Avoid. If unavoidable, declared `extern` in exactly one header, defined in exactly one `.c` | — |
| Macros and compile-time constants | `UPPER_SNAKE_CASE` with unit suffix | `INPUT_TIMEOUT_MS`, `MANUAL_MAX_HZ` |
| Enumerators | `UPPER_SNAKE_CASE`, prefixed with the enum's subject | `STATE_RUNNING`, `FAULT_MODBUS`, `INTERLOCK_SNAPSHOT_STALE` |
| Bit-mask constants | `..._BIT` for a single bit, `..._MASK` for several | `V20_STATUS_FAULT_BIT` |
| Booleans | Predicate that reads as a true statement; no negatives | `valid`, `relay_ok`, `estop_pressed`, `has_valid_measurement`; never `not_ready` |
| Counts and indices | `..._count`, `..._index` | `transition_count` |
| Language | English only, for identifiers and comments | `PidController`, not `Regelaar` |

Avoid single-letter names except loop indices (`i`, `j`) and well-known math symbols in short numeric functions.

---

## 5. Physical quantities and units

Every variable, field, parameter and constant that holds a physical quantity carries its unit as a suffix. The suffix is part of the name, separated by an underscore, and lower case in variables, upper case in macros.

| Quantity | Suffix | Example |
|---|---|---|
| Time, milliseconds | `_ms` | `now_ms`, `COMMAND_TIMEOUT_MS` |
| Time, microseconds | `_us` | `started_us` |
| Time, seconds | `_s` | `sample_s`, `tau_s` |
| FreeRTOS ticks | `_tick` / `_ticks` | `measured_tick`, `timeout_ticks` |
| Frequency | `_hz` | `actual_hz` |
| Pressure | `_pa` | `differential_pressure_pa` |
| Velocity | `_mps` | `airspeed_mps`, `target_airspeed_mps` |
| Acceleration | `_mps2` | `max_acceleration_mps2` |
| Jerk | `_mps3` | `max_jerk_mps3` |
| Angle | `_deg` or `_rad` | `phase_margin_deg` |
| Angular velocity | `_rad_s` | `rotor_rad_s` |
| Rotational speed | `_rpm` | `nominal_rpm` |
| Voltage / current | `_v` / `_a` | `supply_v` |
| Torque | `_nm` | `load_torque_nm` |
| Inertia | `_kgm2` | `inertia_kgm2` |
| Density | `_kg_m3` | `air_density_kg_m3` |
| Temperature | `_c` | `temperature_c` |
| Percent | `_pct` | `output_pct` |
| Hundredths of a hertz (V20 register) | `_centihz` | `reference_centihz` |
| Dimensionless | no suffix, but document it | `cp` |

Rules:

- `_ms` means **milliseconds only**. It must never mean metres per second.
- A quantity named generically (`value`, `speed`, `output`) is not allowed in new code; use `airspeed_mps`, `output_pct`.
- Rates combine units with `_per_`: `gain_mps_per_hz`, `slew_hz_per_s`.
- *Decision D-4 (legacy wire names):* existing TCP, JSON and CSV fields such as `airspeed_ms`, `max_airspeed_ms`, `flow_mean_ms` keep their names until a protocol version change is approved. Internally the code uses `_mps` and converts at the boundary. These legacy names are listed in `docs/` and must not be copied into new fields.

One quantity, one name, in firmware, backend, HMI and documentation:

| Concept | Name |
|---|---|
| Measured airspeed | `airspeed_mps` (wire: `airspeed_ms`, legacy) |
| Requested airspeed | `target_airspeed_mps` |
| Shaped (curve) airspeed reference | `reference_airspeed_mps` |
| Pitot differential pressure | `differential_pressure_pa` |
| Requested V20 frequency | `requested_hz` |
| Frequency reported by V20 | `actual_hz` |
| Controller output | `output_pct` |

---

## 6. C data types

| Use | Type | Notes |
|---|---|---|
| Modbus register, V20 STW/ZSW/HSW/HIW | `uint16_t` | Never `int` |
| Raw DI levels / DO image | Smallest fixed-width unsigned that holds all bits (`uint8_t` for 8 bits; `uint32_t` acceptable when shared atomically) | Document bit meaning |
| Boolean state | `bool` | Never an integer flag |
| FreeRTOS ticks and durations in ticks | `TickType_t` | Age = `(TickType_t)(now - then)`; convert with `pdMS_TO_TICKS` |
| High-resolution timestamps | `int64_t` µs from `esp_timer_get_time()` | Do not truncate to 32 bits if the value is later compared with another timestamp |
| Millisecond timestamps | `uint32_t` only for local, wrap-safe age arithmetic | Never widen a wrapped 32-bit value into a 64-bit comparison |
| Array index, element count, buffer size | `size_t` | |
| Event counters, sequence numbers | `uint32_t` | Wrap is allowed; compare with `!=` or signed difference |
| Physical measurement and control math | `float` | ESP32-S3 has a single-precision FPU. Use `double` only with a written justification (accumulation, long integration) |
| Floating literals | Always with `f` suffix in `float` context | `100.0f`, never `100 *` mixed with floats |
| Machine state, fault, mode, result codes | Named `enum` type | Function parameters use the enum type, not `unsigned` or `int` |
| Bit masks of enum flags | `uint32_t` | Single values still use the enum type |
| GPIO numbers, active levels with `-1` sentinel | `int` (matches ESP-IDF) | Only in `MachinePins.h` / `AppConfig.h` |

Rules:

- No implicit narrowing. Cast explicitly and only after a range check (`(uint16_t)lroundf(x)` after validating `x`).
- No mixed signedness in comparisons.
- Check every `float` input from outside the module with `isfinite()` before use.
- Converting a `float` to an integer is undefined for NaN and out-of-range values: validate first.
- Overflow, underflow and timestamp rollover must be considered for every counter and time value; write the reasoning in a comment where it is not obvious.

---

## 7. Time and freshness

- Two time bases only: FreeRTOS ticks for inter-task freshness, `int64_t` µs from `esp_timer` for timing measurement and correlation with the V20 driver.
- Every time-sensitive message carries the timestamp of its **acquisition**, plus a validity flag. Publishing, copying or peeking a value never refreshes its timestamp.
- A failed acquisition keeps the timestamp of the last successful one.
- Each consumer checks age with one shared helper and one named constant per data item. Different consumers of the same data use the same constant unless a documented reason exists.
- Read the clock **after** reading the queue when computing an age, so a value published by another core in between cannot produce a negative (wrapped) age.
- Distinguish: message received, new measurement received, measurement valid, measurement fresh enough.

---

## 8. Files and headers

- `#pragma once` as the include guard (supported by every compiler used here; existing convention).
- Every header is self-contained: it compiles when included first in an empty `.c` file.
- File layout, using the existing 79-character `/` banner lines:
  1. File information block (file name, one-sentence purpose, author)
  2. `#pragma once` (headers)
  3. System includes (`<...>` and ESP-IDF headers), FreeRTOS includes, application includes, in that order, each group alphabetical
  4. Public definitions (macros)
  5. Public types (enums, then structs)
  6. Public declarations (`extern` objects, avoid)
  7. Function declarations
  8. `static inline` helpers last
- Types are declared before the functions that use them. Do not append new types at the end of a header after the function list.
- One module per `.c`/`.h` pair. The header exposes only what other modules need.
- No `extern "C"` guards in firmware headers (pure C project) unless a header is really shared with C++.

---

## 9. Functions and parameters

- Do one thing; a function longer than ~80 lines or nested deeper than 3 levels needs a reason.
- Input pointer parameters are `const` when not modified. Output parameters come last and are checked for `NULL` in public functions.
- Return values: `bool` for success/failure when the caller cannot do anything different per error; a result `enum` when it can; `esp_err_t` only at ESP-IDF boundaries.
- Do not return pointers to `static` buffers except for constant name strings.
- No hidden side effects in functions named `Get`, `Is`, `Has`, or in "query" functions.
- `static` for every function and file-scope variable that is not part of the public interface.

---

## 10. Initialization and ownership

- Every module has one `Module_Init()` that is called once before any task uses it. Name query functions `Module_IsReady()`, never `Init`.
- All required queues, mutexes, event groups and hardware interfaces are created and verified before the first application task starts. The machine stays non-operational if any required resource is missing.
- Each piece of runtime state has exactly one owning task. Other tasks receive copies through a queue or read it through a function that copies under a lock.
- Queue messages are trivially copyable structs. No pointers in queue messages unless ownership and lifetime are documented next to the type.
- Prefer static allocation (`xQueueCreateStatic`, static task buffers) for objects that live for the whole runtime.
- Initialize every variable at its declaration. Zero-initialize structs with `= {0}` or a compound literal.

---

## 11. FreeRTOS rules

| Primitive | Use for |
|---|---|
| One-element queue + `xQueueOverwrite` / `xQueuePeek` | Latest value (snapshots, measurements, status) |
| FIFO queue | Commands and requests that must be processed in order. Define and document the overflow policy (reject and report, never silently drop a safety-relevant command) |
| Mutex | Exclusive access to a shared hardware resource (the I2C bus) |
| Spinlock (`portMUX`) | Short copies of scalar or small struct state, ISR-shared latches. No calls, no logging, no blocking inside |
| Event group | Initialization/readiness bits and idempotent events (STOP request) |
| Task notification | ISR → task wake-up (control clock) |

Rules:

- Safety-critical stops never depend on queue delivery alone (E-stop latch in ISR, independent checks in ModbusTask and the DO writer).
- No indefinite blocking (`portMAX_DELAY`) in periodic tasks. Every wait has a bounded timeout and defined failure behaviour.
- Periodic tasks use `vTaskDelayUntil` (or the GPTimer notification) with a named period constant.
- Keep queue items small in high-rate paths. Large diagnostic records are built on request, not copied every cycle.
- No `ESP_LOGx`, `printf` or string formatting in the control (100 Hz) or Modbus (1 kHz) paths, except rate-limited and documented.
- Every task's core, priority, stack, period, inputs and outputs are listed in the task table in `ESP32/README.md`. Changing any of them requires approval and an update of that table.
- The airspeed control task must not wait on HMI communication, pressure-tap acquisition, logging or calibration.

---

## 12. Error handling, faults and logging

| Severity | Meaning | Mechanism | Machine effect |
|---|---|---|---|
| Info | Normal event | `ESP_LOGI`, telemetry | None |
| Warning | Degraded but operable | `ESP_LOGW`, diagnostic counter | None |
| Recoverable error | One failed attempt, retry or age-out handles it | Result enum, counter | None until a freshness limit expires |
| Communication failure | A link or device stopped answering within its limit | Freshness check → `FaultReason` | FAULT when required in the current state |
| Hardware fault | Device reports a fault (V20 ZSW fault bit, sensor diagnostic status) | `FaultReason` | FAULT |
| Safety-critical fault | E-stop, safety relay, interlock, timing overrun | ISR latch / state machine | FAULT with highest priority; physical RESET required |

Rules:

- Keep these concepts in separate variables: communication OK, measurement valid, measurement fresh, device ready, device faulted, machine ready. Never fold them into one boolean.
- Faults are `FaultReason` values with codes from `FaultCodeRegistry.h`. That registry is the single source for firmware, `HMI/backend/fault_codes.json` (generated) and `docs/FAULT_CODES.md`.
- `ESP_ERROR_CHECK` only during start-up and for programming errors. At runtime, map errors to results and faults.
- Never suppress an error just to quiet a warning or a fault message.
- One `static const char *TAG = "ModuleName";` per file. Log messages are English, start with a capital, contain `key=value` pairs for numbers, and no trailing period.
- Do not log the same condition every cycle; log on change or rate-limit.

---

## 13. Comments and documentation

- Comments explain **why** and **constraints** (units, ranges, timing, safety assumptions), not what the next line does.
- Every public function has a short comment in its header: purpose, units, ranges, thread context (which task may call it), and what failure means.
- Every `AppConfig.h` parameter has: unit, classification (`fixed`, `adjustable`, `safety-critical`, `legacy`), and what changing it affects. Remove legacy parameters once unused.
- Cite manufacturer documentation for register maps, status bits and polarities (document, revision, page).
- Keep `ESP32/README.md`, `HMI/README.md` and `docs/` in step with the code in the same commit.

---

## 14. C formatting

Enforced by `ESP32/.clang-format` (added in Phase 1, applied in Phase 2 in a separate commit):

- 4 spaces, no tabs; 100-column limit.
- Allman braces for functions and control statements.
- Always use braces for `if`/`else`/`for`/`while` bodies, even single statements (new and modified code).
- One declaration per line for struct members in new code; group related members with a comment.
- Pointer star binds to the name: `const uint8_t *data`.
- Includes are ordered by hand (section 8); clang-format does not reorder them.

Static analysis: `ESP32/.clang-tidy` (advisory), Cppcheck (advisory), compiler `-Wall -Wextra` with zero warnings in project sources.

---

## 15. Python

- PEP 8, enforced with Ruff using `HMI/ruff.toml`. Line length 120.
- `snake_case` functions, variables and modules; `PascalCase` classes; `UPPER_SNAKE_CASE` constants.
- Same unit suffixes as section 5.
- One statement per line. No `;` separators, no one-line `if x: y` blocks in new or modified code.
- Type hints on public functions in `backend/`. Pydantic models validate all external input (HTTP bodies, config files).
- Use a module logger: `logger = logging.getLogger(__name__)`. No root-logger calls.
- Raise `ValueError` for invalid requests (mapped to HTTP 400), `OSError` for storage problems (503). Never use a bare `except:`; catch the narrowest exception and log it.
- No blocking I/O in `async` functions; use `asyncio.to_thread`.
- The backend binds to `127.0.0.1` only.
- Keep UI modules focused; a new feature gets its own `native_*.py` panel rather than growing `desktop.py`.
- Tests use `unittest` and live in `archive/tests/HMI/` (run from `HMI/`, see `HMI/README.md`).

---

## 16. Scripts and MATLAB

- Shell scripts: `#!/usr/bin/env bash`, `set -euo pipefail`, quote every variable.
- PowerShell: `$ErrorActionPreference = 'Stop'`.
- MATLAB: parameters at the top with units in comments; values that also exist in `AppConfig.h` must reference it in a comment and be kept equal.

---

## 17. Configuration and single source of truth

| Kind | Authoritative location |
|---|---|
| Pins, DO bits, bus pins | `ESP32/include/MachinePins.h` |
| Machine parameters, limits, timeouts, task periods | `ESP32/include/AppConfig.h`, grouped by subject |
| Bench / commissioning overrides | PlatformIO environment `build_flags`, never edits of defaults (*Decision D-2*) |
| Task core, priority, stack | One table in `ApplicationTasks.c`, mirrored in `ESP32/README.md` |
| Fault codes | `ESP32/include/FaultCodeRegistry.h` (HMI JSON generated from it) |
| V20 register addresses and status bits | `ESP32/include/V20Modbus.h` (one definition, with manual reference) |
| HMI settings | `HMI/config/config.json` via `backend/models.py` |
| Limits shared by ESP32 and HMI | Firmware is authoritative; the HMI reads them from telemetry and refuses to operate on a mismatch |

No magic numbers in logic. A literal is acceptable only for 0, 1, array sizes derived from `sizeof`, and mathematical constants with a comment.

Do not create one oversized configuration file. Keep runtime state, measurements, communication data, control parameters and safety parameters in separate structures.

---

## 18. Testing and verification

- Every behaviour change comes with a host test that fails before and passes after.
- Run before committing: the host C suite, the HMI suite, and a PlatformIO build. State what could not be run.
- After every logical change: build, check warnings, run static analysis, run tests, check protocol compatibility, confirm safety logic is unchanged, review the diff for unrelated changes.
- Report which verification needs physical hardware. Never claim a hardware fix from a compile or a host test.
- Do not skip, disable or weaken a test to make it pass.

---

## 19. Git

- Branch per task; never commit directly to `main`.
- Conventional Commits: `feat:`, `fix:`, `refactor:`, `test:`, `docs:`, `build:`, `ci:`, `chore:`, optionally with scope (`fix(modbus): ...`).
- One logical change per commit. Never combine formatting or renaming with a behaviour change.
- No force push, history rewrite, branch deletion, merge to `main` or push without authorization.
- Do not commit build output, binaries, logs, IDE-local settings, secrets (`OtaLocalConfig.h`) or large media.
- Firmware releases use Semantic Versioning once versioning is introduced.

---

## 20. AI coding agents

Agents follow this file exactly like human developers. In addition:

- Inspect repository, branch and `git status` before changing anything.
- Make targeted changes; no unrequested rewrites, frameworks or restructuring; root cause over workaround.
- Ask before decisions that affect hardware, safety, architecture or existing functionality.
- After a task, report: root cause, implementation, modified files, verification, engineering considerations, remaining actions. Never hide a failed test.
