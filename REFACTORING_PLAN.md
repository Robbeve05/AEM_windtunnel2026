# Wind Tunnel Refactoring Plan

| Item | Value |
|---|---|
| Status | Proposal. **Nothing in Phase 2 or 3 starts without Robbe's approval** |
| Inputs | [SOFTWARE_REVIEW.md](SOFTWARE_REVIEW.md) (finding IDs), [CODING_STANDARD.md](CODING_STANDARD.md) |
| Branch | `standardization` (rebased onto `main` after the laptop work is committed, decision D-10) |

Principles for every step:

- One logical change per commit, Conventional Commit message, its own verification.
- Never mix formatting or renaming with behaviour changes.
- Behaviour-neutral steps first, then approved behaviour changes, each separately.
- Firmware is never flashed or operated automatically. Steps marked **HW** need a bench check by Robbe before merge.

Legend: **Risk** L/M/H. **Approval**: "Phase" = covered by approving the phase list; "Explicit" = needs its own yes because it touches safety, timing, protocol, pins or state transitions.

---

## Phase 1 – Analysis (this branch, done)

| Deliverable | Status |
|---|---|
| `SOFTWARE_REVIEW.md` with findings, task/queue overview, architecture and state diagrams, archive candidates | Done |
| `CODING_STANDARD.md` | Done (draft, decisions pending) |
| `REFACTORING_PLAN.md` | Done |
| `CLAUDE.md`, `AGENTS.md` pointing to the standard | Done |
| Tool configuration (`ESP32/.clang-format`, `ESP32/.clang-tidy`, `HMI/ruff.toml`, `.editorconfig`) | Added, **not applied** and not wired into the build or CI |

---

## Phase 2 – Low-risk standardization

Goal: consistency without any functional change. Each item is one commit unless noted.

| ID | Change | Findings | Risk | Approval | Verification |
|---|---|---|---|---|---|
| P2-01 | `ci:` install `requirements-test.txt` in the HMI job | D-02 | L | Phase | CI green |
| P2-02 | `ci:` add a Linux job: portable host C cases with GCC, `ESP32/tests/test_source_layout.py`, `test_acquisition_layout.py`, Ruff lint on `HMI/` (advisory first) | S-09 | L | Phase | CI |
| P2-03 | `chore:` untrack generated artefacts: `output/**/.pio/`, `*.exe`, `*.obj`, tracked `*.log`, generated `v20-*-io/` configs, LaTeX build files; extend `.gitignore` | Section 13, A-07, A-08 | L | Phase | `git status` clean after a local build; nothing in `ESP32/` or `HMI/` touched |
| P2-04 | `chore:` create `archive/` with `README.md` inventory and `git mv` the approved candidates (one commit per group: tools, simulation, patch scripts, experiments) | A-01, A-02, A-05, A-06, A-09, A-11, A-13 | L | Explicit list (D-6) | PlatformIO build, host tests, HMI tests, `grep` for references |
| P2-05 | `chore:` move V20 diagnostic firmware and monitor scripts to `tools/` | A-03, A-04 | L | D-6 | Diagnostic project still builds (`pio run` in its folder) |
| P2-06 | `fix:` resolve `Simulation/` vs `simulation/` case collision | D-04 | L | D-6 | Fresh clone on Windows shows no changes |
| P2-07 | `refactor:` remove unused configuration macros and dead event bits (`EVT_NEW_COMMAND`, `EVT_SENSOR_UPDATED`, START/RESET button bits; simplify `ControlTask.c:466-467`) | D-03, D-08, M-09 | L | Phase | Host tests (`control`, `startup`, `safety_handoff`), PlatformIO build, `grep` |
| P2-08 | `refactor:` move V20 ZSW bit masks and HSW scaling to `V20Modbus.h`; replace literals in ControlTask and ModbusTask; name the `0.2f` Hz stopped tolerance | D-06, S-12d | L | Phase | Host tests `v20*`, `modbus_task*`, `control*`; binary-equivalent logic review |
| P2-09 | `refactor:` remove HMI unused imports and the unused variable; replace root-logger calls | D-08, M-10 | L | Phase | HMI tests |
| P2-10 | `docs:` fix README drift, document eight states, task table incl. ModbusTask stack monitor gap, unit-suffix legacy wire names | D-07, M-01 | L | Phase | Review |
| P2-11 | `style:` apply `.clang-format` to firmware sources, **one commit, no other change** | Section 14 of the standard | L | Phase | Build produces no new warnings; host tests; `git diff -w --stat` reviewed |
| P2-12 | `style:` Ruff autofix of import order and safe fixes in `HMI/`; `ruff format` only if D-5 approves | M-10 | L | D-5 | HMI tests |
| P2-13 | `refactor:` internal renames that do not cross a protocol or file-format boundary, one module per commit: `_ms`→`_mps` for velocities in `TorqueModel`, `AppConfig` (`DISTURBANCE_AMPLITUDE_MS`, `ALLOWABLE_ERROR_MS`), `PitotDiagnostics`; `Regelaar`→`PidController`; `LUCHTSNELHEID_NOM`→`NOMINAL_AIRSPEED_MPS`; `SystemState_t`→`MachineState`, `FaultReason_t`→`FaultReason`; `SensorLib_*`→`PressureSensors_*`; `ModbusTask_Init`→`ModbusTask_IsReady`; `INTERLOCK_*` prefixes | M-01, M-02, M-03, M-04 | L | Phase (+ D-1) | Build, host tests, telemetry text compared before/after on the simulation build (field names must be identical) |
| P2-14 | `refactor:` explicit `float` literals and casts flagged by `-Wconversion` in averaging code; `size_t` for indices; enum types instead of `unsigned` for `control_type` | Section 8 | L | Phase | Host tests |
| P2-15 | `chore:` remove `.vscode/settings.json` absolute path; move `upload_port` to a local, ignored override | D-09c, D-09d | L | Phase | `pio run` still works |

Exit criteria for Phase 2: CI green on all jobs, PlatformIO build without new warnings, host and HMI test counts unchanged or higher, telemetry protocol byte-identical in the simulation build, `git diff` contains no behaviour change.

---

## Phase 3 – Architectural and behavioural improvements

Each item is a separate branch-commit series with its own approval, test and, where marked, hardware check. Order is by value and independence.

| ID | Change | Findings | Risk | Approval | HW | Verification |
|---|---|---|---|---|---|---|
| P3-01 | Bench commissioning flags into `[env:waveshare_s3_bench]`; `main` defaults uncommissioned; frequency-model flags 0 until identified | SA-01 | M | **Explicit** | Yes | Both environments build; default build reports `V20_RUN_COMMISSIONED=0` at start-up and blocks READY; bench build behaves as today |
| P3-02 | `TaskQueues.h/.c` and `TaskMessages.h`: static handles, `xQueueCreateStatic`, central lengths, one verification function; remove global `extern` block from `TaskData.h` | M-06, §21 | M | Explicit (startup path) | Yes (boot) | Host startup tests; boot log shows identical task list; heap free increases |
| P3-03 | D-01: `int64_t entered_us` (or epoch token) for V20 start/stop confirmation | D-01 | M | **Explicit** (state-machine timing) | Yes | New host test with simulated 2³² ms wrap; existing `v20_*`/`control*` tests |
| P3-04 | D-05: derive DI mask and bit index from `MachinePins.h`, add contiguity `_Static_assert` | D-05 | M | **Explicit** (safety inputs) | Yes (I/O check of all 8 inputs) | `safety_events` test, IO configuration test, manual DI walk-through |
| P3-05 | Measure on hardware: copy times and run-time stats for `motor_status`, `telemetry`, 12 kB formatting; NVS commit impact on control timing | S-01, S-02, S-08 | L | Phase | Yes | Report with numbers before P3-06/P3-07 |
| P3-06 | Split `Telemetry` into a small runtime snapshot and an on-demand fault/diagnostic record; lamps and Heartbeat use the small one; full detail built only for `DETAIL`/STATUS | S-01, S-10, M-05 | M | **Explicit** (timing) | Yes | Telemetry text unchanged; jitter equal or lower |
| P3-07 | Publish `motor_status` at 100 Hz or on change instead of 1 kHz; one freshness rule with acquisition timestamp | S-01, S-06 | M | **Explicit** (drive feedback timing) | Yes | `modbus_task*`, `v20_*`, `control*` tests; bench start/stop |
| P3-08 | Remove the redundant DO writer mutex (single owner) or make its wait bounded | S-07 | L | Explicit (DO1 path) | Yes | `outputs_*`, `i2c_concurrency` tests |
| P3-09 | Consolidate diagnostic vocabulary: one HMI diagnostic struct replacing duplicated `ReadyDiagnostics` fields, keeping every state-machine predicate | M-05 | M | Explicit (protocol if fields change) | No | Protocol diff reviewed with HMI parser tests |
| P3-10 | FILTER command only outside STARTING/RUNNING/STOP (or via ControlTask) | S-04 | L | **Explicit** (D-7) | No | New host/protocol test |
| P3-11 | Pitot boot zero accepted only with V20 at 0 Hz, or plausibility band | S-03 | M | **Explicit** (D-8) | Yes | `control_pitot`, `sensors` tests + bench reboot with fan running |
| P3-12 | Allow remote STOP from the HMI backend | S-12f | L | Explicit (D-7) | Yes | HMI tests; bench STOP from UI |
| P3-13 | On-request pressure-tap acquisition with request IDs | S-11 | M | **Explicit** (D-9) | Yes | New tests before enabling taps |
| P3-14 | Wire-name migration `_ms`→`_mps` with protocol version field and HMI fallback | M-01 | M | **Explicit** (D-4) | No | HMI parser tests for old and new firmware |
| P3-15 | ESP32 reports its limits in telemetry; HMI checks them at connect | M-11 | L | Explicit (protocol) | No | HMI tests |
| P3-16 | Split `desktop.py` into panels without behaviour change | M-10 | M | Phase 3 approval | No | Native smoke test from CI, manual UI check |
| P3-17 | Enable `-Werror` for project sources, clang-tidy and Cppcheck as blocking CI checks after warnings are cleared | §15 | L | Phase | No | CI |

### Phase 3 status (2026-12-08)

Robbe approved P3-02, P3-03, P3-04, P3-08, P3-10, P3-12 and P3-17 as one commit on `standardization`. All are host-tested; none is bench-validated yet. Every other P3 item is still open and unapproved.

| ID | Status | Implementation | Bench check still needed |
|---|---|---|---|
| P3-02 | Done | `TaskMessages.h` (types), `TaskQueues.h/.c` (handles, `TASK_QUEUE_*_LENGTH`, `xQueueCreateStatic`/`xEventGroupCreateStatic`, `TaskQueues_Verify()`); `TaskData.h` keeps only task entry points. Same lengths, sizes, creation order and semantics | Boot log: identical task list, no allocation error, free heap about 3.6 kB higher (queue storage moved to `.bss`) |
| P3-03 | Done | `StateMachine_EnteredUs()` rebuilds the 64-bit entry time from `entered_ms`; ControlTask passes it to `ModbusTask_StartConfirmed`/`StopConfirmed`. Identical to `entered_ms * 1000` before the first wrap; timeouts unchanged | Normal start/stop confirmation (the wrap itself cannot be bench-tested in practice) |
| P3-04 | Done | `BOARD_DI_FIRST_GPIO`/`BOARD_DI_COUNT` in `MachinePins.h`; `SafetyIO.c` derives mask and bit index; `_Static_assert` for contiguity and for the unchanged mask `0xff << 4` | Walk all 8 DIs and compare `raw_levels` in DETAIL |
| P3-08 | Done | Writer-mutex wait bounded by `OUTPUT_WRITER_LOCK_TIMEOUT_MS` (20 ms). Timeout returns false (existing `outputs_ok` failure path), still writes the DO1 de-energise image, drops an energise request, and the lock holder does not report its image as acknowledged | DO1 on/off and lamp cycling, no `OUTPUT_ACK_MISSING` events in normal use |
| P3-10 | Done | `PiProtocol_StateAllowsCommand()`: MODE and FILTER refused in STARTING/RUNNING/STOP with `ERR MODE_OR_STATE` | `FILTER` from the HMI in READY (accepted) and RUNNING (refused) |
| P3-12 | Done | `POST /api/tunnel/stop` sends `STOP` (controlled-stop path, same as the physical STOP button); simulation calls `tunnel.stop()`. 503 with "use the physical STOP button" when not delivered | STOP from the UI while RUNNING: controlled ramp to STOP, then READY rules unchanged |
| P3-17 | Partly | `-Werror` on the `src` component only (ESP-IDF unaffected); build has zero warnings. clang-tidy is not clean (4 findings in 5 pure modules; the rest need ESP-IDF headers) and Cppcheck is not installed, so both stay advisory and are not in CI | None |

Not proposed, on purpose:

- Converting ISR latches, the ModbusTask mailbox or diagnostic counters to queues (SOFTWARE_REVIEW.md section 9).
- Removing any of the four independent safety evaluations (state machine, ModbusTask, DO writer, V20 driver).
- Changing task priorities, periods, core affinity, Modbus timing, register addresses or pins.
- Introducing C++, new frameworks or new runtime dependencies.

---

## Phase 4 – Verification (after every logical change)

| Check | How | Who |
|---|---|---|
| Firmware build | `pio run -e waveshare_s3` (and bench env after P3-01) | CI + local |
| Compiler warnings | Zero new warnings in project sources | CI |
| Static analysis | clang-tidy, Cppcheck (advisory until P3-17) | CI |
| Host tests | `archive/tests/ESP32/run_host_tests.ps1` (Windows) and Linux job | CI |
| HMI tests | `python -m unittest discover -s ../archive/tests/HMI -t ../archive/tests/HMI` from `HMI/` with `requirements-test.txt` | CI |
| Protocol compatibility | Simulation build telemetry and command replies compared with the previous build | Local |
| Safety logic intact | Review of `StateMachine.c`, `SafetyIO.c`, `ModbusTask.c`, `DigitalOutputs.c` diffs; safety host tests | Reviewer |
| Diff hygiene | No unrelated files; no generated files | Reviewer |
| Hardware (**HW** items) | E-stop, relay feedback, STOP, START, RESET sequence; V20 starts and stops over Modbus only (no DO1 relay since 2026-12-14); V20 OFF1/RUN/stop confirmation; Pitot zero; timing counters in telemetry | Robbe on the bench, motor isolated first |

---

## Archive procedure (Phase 2, P2-04)

1. For each approved item: search includes, imports, CMake/PlatformIO sources, scripts, systemd units, docs and tests for references (`git grep`).
2. `git mv` into `archive/<purpose>/`, keeping the original sub-structure.
3. Add an entry to `archive/README.md`: original path, new path, purpose, reason, replacement, date, dependency check performed, limitations.
4. Confirm `archive/` is excluded from: PlatformIO sources (explicit list in `ESP32/src/CMakeLists.txt`), HMI imports and deployment scripts, Ruff and clang-format configs.
5. Rebuild firmware, run all tests, check deployment scripts (`HMI/deploy/*.sh`) for paths.
