# Avans Windtunnel — Native PySide6 HMI

The only operator interface is the native Qt application (`desktop.py`). The local FastAPI backend (`main.py`) remains responsible for acquisition, ESP32 Ethernet communication, measurements, calibration sequencing, persistent storage and exports. The browser-based operator frontend has been removed.

## Native interface

Six pages: Overview, Raw Data, Aerodynamic Analysis, Measurements, Storage, Settings. Aerodynamic Analysis has Overview, Cp Distribution, Aerodynamic Coefficients and Compare tabs. Prepare pressure experiments from the New experiment card on its Overview tab, explicitly choose simulation for hardware-free testing, then follow the numbered steps to acquire, analyze and export. Layout, colours and component rules are in [HMI_DESIGN_STANDARD.md](../HMI_DESIGN_STANDARD.md); the appearance (light or dark) is chosen in Settings > General. See [aerodynamic analysis](AERODYNAMIC-ANALYSIS.md) for mathematics, API, hardware adapter requirements, validation and Windows/Pi instructions.

Settings has two tabs: General and Calibration. Calibration uses the existing ESP32 MANUAL mode, physical START/STOP and the FastAPI calibration endpoints. It supports configuration of 10–50 Hz, 5 Hz steps and 5-second averaging, live stability/status, plot, history, CSV/JSON export, Save & Activate and Reset Fan Calibration. Calibration lookup/CRC/NVS and torque-PID execution remain in ESP32 firmware.

On the Overview page, ESP32 `WAIT` telemetry lists only the reported conditions blocking `WAIT` → `READY`. In the control panel on the right, expand **System diagnostics** to see all reported safety, reset, V20/Modbus, sensor and Pi signals, the V20 status word, and Modbus error/timeout counters. This display is read-only and requires firmware that sends the optional `diag_*` STATUS fields; older firmware remains compatible and reports diagnostics as unavailable.

## Local development

On **Windows**, install `requirements-desktop.txt`, then use **`python start_windows.py`** instead of starting `desktop.py` alone. The launcher starts the matching local FastAPI backend if port 8000 is free, opens the native Qt HMI, and stops only the backend process it started when the HMI exits. If an incompatible/old server is already on port 8000 it refuses to launch rather than quietly showing a misleading `HMI ONLINE`.

If `Save graph scale` shows **Not Found**, your native app is newer than the running FastAPI process. Locate the backend process using PowerShell `Get-NetTCPConnection -LocalPort 8000 -State Listen`, check the process name/command line before stopping it, then run `python start_windows.py` from the **updated HMI directory**. Never kill an unrelated process.

For manual development, start `python -m uvicorn main:app --host 127.0.0.1 --port 8000 --workers 1`, then `python desktop.py` from a second terminal. For headless GUI smoke tests set `QT_QPA_PLATFORM=offscreen`. Only one backend worker is supported; avoid `--reload` during recording.

## Raspberry Pi deployment

Use `deploy/setup-pi-from-github.sh` for initial installation from `main`, or `deploy/update-pi.sh` for updates. `deploy/install-pi.sh` installs a local systemd backend service and a native PySide6 desktop launcher. Do not expose the backend publicly. All existing measurement data and configuration are retained by the installation/update scripts.

## Physical safety

Remote START/RESET are unavailable. `POST /api/tunnel/stop` requests a controlled stop: with the ESP32 it sends `STOP`, which the firmware handles exactly like the physical STOP button; in simulation it stops the simulator. If the request cannot be delivered the API returns 503 and the operator must use the physical STOP button. A remote STOP is never an emergency stop. ESP32 operational interlocks, drive commissioning, safety circuit and physical STOP remain authoritative. Successful GUI/API tests do not commission real hardware. OTA remains maintenance-gated.

## API

The local API endpoints remain for Qt, including `/api/status`, `/api/config`, `/api/measurement/*`, `/api/storage/*` and `/api/calibration/fan/*`. These are backend interfaces, not a second browser HMI.

## Offline dynamic identification

Saving calibration also exports `dynamics.json` and `dynamic_transitions.csv`. Settings → Calibration shows measured V20 frequency, filtered Pitot airspeed versus fitted response, K/tau/L, fit quality, residual warnings, data completeness and candidate ISA PI **Kp/Ti**. Lambda is configurable for advisory simulation; it never sends controller gains. The fitted effective plant includes the existing pressure-filter dynamics, so no additional measurement filter is introduced. Unit-step simulation assumes 0–50 Hz limits and a 2 Hz/s drive ramp, which requires physical verification.

The read-only `/api/calibration/fan/runs/{id}/dynamics?lambda_s=2.0` endpoint recalculates candidate tuning/simulation without editing the saved identification or activating hardware. Numerical fit acceptance, independent model validation and hardware commissioning remain separate. Historical runs without dynamics exports still open. See [controller design](../docs/control/TORQUE-CONTROL.md).

The gain-schedule card distinguishes three things: the **candidate** schedule calculated from the selected run and λ (`GET /api/calibration/fan/runs/{id}/schedule?lambda_s=`, read-only), the **approved** schedule stored on the HMI as `schedule.json` (`POST .../schedule/approve`), and the configuration **active** on the ESP32, taken only from ESP32 telemetry. Save & Activate transfers an approved schedule; `POST .../schedule/commission` (with the CRC as confirmation) marks it commissioned after the hardware tests. A live card shows the ESP32's own scheduling point, Kp, Ki, Ti, feedforward and PI correction, plus the run phase, requested and effective setpoint, unrestricted and limited command, the frequency band of the current state, PI active, the error, P and I terms, the tracking source, tracking error and V20 status age. The HMI never computes or sends controller gains. See [gain scheduling](../docs/control/GAIN-SCHEDULING.md).

Continuous running is only allowed at 10–50 Hz ([frequency limits](../docs/control/FREQUENCY-LIMITS.md)). The HMI refuses a manual frequency between 0 and 10 Hz, calibration points below 10 Hz, and ends the calibration ramp-down at 10 Hz; the physical STOP then lets the V20 ramp to 0 Hz.

Run `python -m pip install -r requirements-test.txt`, then `python -m unittest discover -s ../archive/tests/HMI -t ../archive/tests/HMI -v` from this folder to include native Qt and PDF export tests. The tests live in `archive/tests/HMI/`; the configuration migration test is `python ../archive/tests/HMI/deploy/test_migrate_config.py`.

The right control panel offers AUTO airspeed, MANUAL frequency and AUTO Reynolds number. Reynolds uses the same AUTO controller and `/api/tunnel/setpoint` endpoint. It requires fresh measured temperature, existing Pitot density, desired Re and chord; it never substitutes a default temperature, clamps a request or starts the fan. See [analysis guide](AERODYNAMIC-ANALYSIS.md#reynolds-setpoint).
