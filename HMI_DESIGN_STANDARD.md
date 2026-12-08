# HMI Design Standard

Design and implementation rules for the native PySide6 operator interface in
`HMI/`. The project-wide rules in [CODING_STANDARD.md](CODING_STANDARD.md)
(section 15 for Python) still apply; this document adds what is specific to the
user interface. Where the two disagree, CODING_STANDARD.md wins.

The order of priorities is the project order: safety, determinism,
correctness, robustness, maintainability, modularity, performance, and only then
appearance. Operational clarity always beats visual polish.

---

## 1. Design language

The HMI combines an Apple-inspired desktop look (Human Interface Guidelines,
macOS) with the ISA-101 high-performance HMI principles for industrial
supervision. It is inspired by macOS, not a copy of it.

| Principle | What it means here |
|---|---|
| Calm, neutral workspace | Light grey workspace, white cards, light sidebars. No gradients, glass, transparency or drop shadows. |
| Avans identity | Avans red (`AVANS_RED`, #c8291e) is the accent: brand block, primary buttons, focus, selected navigation and the main graph series. |
| Colour means something | The accent marks interaction and brand only. Green, amber and red status tones (section 6) are never decorative. An alarm is always a filled red badge or notice with a word, so it cannot be mistaken for the red accent. |
| Clear hierarchy | One page title, one card title per card, captions in secondary grey, values in primary text. |
| Words before colour | Every status is a word (READY, FAULT, STALE, OFFLINE). Colour repeats the word; it never replaces it. |
| Few, consistent components | Cards, badges, notices, buttons and inputs look and behave the same on every page. |
| Restraint | No animation. Secondary information sits behind disclosure rows (›) so each screen shows only what the operator needs. |

## 2. Application architecture

The HMI is a local Python application. There is no browser frontend.

```
desktop.py            Main window: navigation, toolbar, overview, raw data, measurements,
                      storage, settings, inspector (machine control panel)
native_aerodynamics.py  Aerodynamic experiment card and analysis panel
native_calibration.py   Settings > Calibration panel
native_diagnostics.py   Read-only diagnostics tree
native_reynolds.py      Reynolds setpoint input
native_components.py    Reusable presentation components (no machine state, no I/O)
theme.py                Design tokens and the single application stylesheet
api_client.py           Asynchronous HTTP access to the local backend
main.py, backend/       FastAPI backend: ESP32 communication, acquisition, storage, analysis
```

Separation of concerns:

| Concern | Owner | Rule |
|---|---|---|
| Machine state and safety | ESP32 firmware | The HMI displays it. It never derives readiness or safety itself. |
| Machine communication | `backend/esp32.py` via FastAPI | Widgets never open sockets or talk Modbus/TCP. |
| HTTP access from the UI | `api_client.ApiClient` | One base URL (`BACKEND_API_URL`), one request path, one download path. |
| Runtime state shown in the UI | `HMIWindow.state` (latest `/api/status`) | Replaced as a whole on every poll; widgets read it, never write it. |
| Data processing | `backend/` | The UI formats numbers; it does not filter or recompute measurements. |
| Configuration | `config/config.json` via `backend/models.Config` | UI limits (for example 0–40 m/s) come from this config, never from literals. |
| Styling | `theme.py` | No colours, font sizes or radii outside `theme.py`. |

Physical START and RESET stay on the machine. The HMI must never gain a remote
START or RESET. Command buttons are enabled only from fresh ESP32 telemetry
(for example READY) and the backend checks the same conditions again.

## 3. Design tokens

All tokens live in `HMI/theme.py`. Change a value there and every widget follows.

| Group | Token class | Examples |
|---|---|---|
| Colour | `ColorTokens` (`LIGHT_COLORS`, `DARK_COLORS`) | `background`, `surface`, `text_secondary`, `accent`, `alarm`, `graph_series` |
| Typography | `Typography` | `body_px` 13, `headline_px` 15, `title1_px` 26, `metric_px` 34 |
| Spacing | `Spacing` | 4 px grid: `xs` 4, `sm` 8, `md` 12, `lg` 16, `xl` 20, `xxl` 24 |
| Radii | `Radii` | `small` 6 (controls), `medium` 10 (cards), `large` 14 (empty states) |
| Dimensions | `Dimensions` | `control_height` 32, `navigation_width` 220, `inspector_width` 360, `toolbar_height` 52 |
| Timing | `Timing` | `status_poll_ms` 100, `indicator_tick_ms` 150, `status_stale_s` 2.0 |
| Graphs | `GraphStyle` | line widths, marker radius, grid divisions |

Rules:

- Use a token, never a literal colour, font size, radius or margin in a widget.
  Layout margins and spacings use `theme.current().spacing`.
- Add a token only when an existing one does not fit; name it by role
  (`text_secondary`), not by appearance (`grey2`).
- `theme.current()` returns the active theme. It is changed only in the GUI
  thread by `HMIWindow.apply_theme()`.

## 4. Typography

The font is the first installed family of `Typography.family_candidates`
(SF Pro Text, Segoe UI Variable/Segoe UI on Windows, Inter, Cantarell or
DejaVu Sans on the Raspberry Pi). Numbers that change (clock, event times, code
values) use the monospace candidates so that digits do not jump.

| Role (object name) | Size | Weight | Use |
|---|---|---|---|
| `pageTitle` | 26 px | bold | One per page, in the page header |
| `pageSubtitle` | 13 px | regular, secondary | Sentence under the page title |
| `inspectorTitle` | 17 px | bold | Title of the right-hand control panel |
| `sectionTitle` | 15 px | semibold | One per card |
| `metricValue` | 34 px | semibold | Primary live values (airspeed, q, temperature) |
| `valueMedium` | 20 px | semibold | Secondary values (recording statistics, summaries) |
| `valueSmall` | 14 px | semibold | Values in grids |
| `fieldLabel` | 11 px | medium, secondary | Caption above a value or input |
| `footnote` | 12 px | regular, tertiary | Hints and explanations |
| `secondaryText` | 13 px | regular, secondary | Longer descriptive text |

11 px is the minimum text size. Captions use sentence case ("Live airspeed"),
not spaced capitals. Units are shown next to every physical value, in SI, with
the symbols from CODING_STANDARD.md section 5 (m/s, Pa, Hz, °C, kg/m³).

## 5. Reusable components

Defined in `native_components.py` (presentation only).

| Component | Purpose |
|---|---|
| `Card` | Rounded container (`card`). Uses stylesheet borders, never `QGraphicsEffect` (Windows compositing bug, see test `test_card_pages_use_direct_native_painting`). |
| `card_layout()` | Standard card padding and spacing. |
| `StatusBadge` | Status word with a tone (`set_status(text, tone)`). |
| `Notice` | Inline tinted message (warnings, lock reasons); ALARM is filled red with white text. |
| `DisclosureSection` | Header row that shows or hides secondary content (details tables, settings, diagnostics). |
| `text_label()` | `QLabel` with a typography role. |
| `legend_item()` | Graph legend line sample and caption. |
| `line_icon()` | Theme-coloured navigation line icons, drawn with QPainter so they look the same on every platform. |
| `set_dynamic_property()` | Change a style property and re-polish only when it changed. |

`desktop.py` also defines `OperatorNumericInput` (validated decimal-comma or
decimal-point entry for setpoints), `FlowChart` (rolling 60 s line graph),
`SignalTower` (painted three-lamp indicator) and `InspectorScrollArea` (keeps
wrapped text from squeezing controls in the narrow control panel).

## 6. Colour usage and status presentation

### Status tones (`theme.Tone`)

| Tone | Meaning | Examples |
|---|---|---|
| `NORMAL` (green) | Expected operation | READY, RUNNING, OK, ONLINE, LIVE |
| `WARNING` (amber) | Attention; not yet abnormal | INIT, WAIT, CHECKING, CONNECTING, RECORDING |
| `ALARM` (red) | Abnormal; operator action or caution needed | FAULT, E-STOP, RESET REQUIRED, telemetry UNKNOWN or STALE, OFFLINE, ERROR |
| `INACTIVE` (grey) | Idle, unavailable or not applicable | IDLE, SIMULATION, OFF, NO DATA |

- Status red is used only for `ALARM`, always as a filled badge or notice with a
  word (white on red). The Avans red accent is used only for interaction (primary
  buttons, focus, selected navigation, links), the brand block and the main graph
  series.
- Every tone appears together with a status word. Colour is never the only cue.
- When telemetry is stale, the HMI says so (UNKNOWN, STALE, "Fan may still
  rotate") and dims the last value; it never shows an old value as if it were live.

### Signal tower

The toolbar shows a three-lamp indicator that mirrors the physical ESP32 signal
tower (green, yellow, red from left to right) next to the machine state word. The
lamp states come only from fresh ESP32 telemetry (`status_indication()`); when
the feed is stale all lamps show `lamp_unknown` and the word is UNKNOWN. The lamp
is an indication, not a safety function.

### Alarm presentation

| Element | Where | Content |
|---|---|---|
| Machine state | Toolbar | Signal tower plus state word, visible on every page |
| Machine badge | Inspector header | State word in its tone |
| State detail | Inspector | Plain sentence, for example "Fault: 0302. Physical RESET required." |
| Warnings notice | Inspector | Backend errors and warnings, joined; "No warnings" in `INACTIVE` tone |
| Event log | Inspector | Latest 8 backend events with local time |
| Dialog | Modal `QMessageBox.warning` | Only for a rejected operator action |

## 7. Screen content

Each screen shows what the operator needs for its task; everything else is one
click away behind a disclosure row.

| Screen | Always visible | Behind a disclosure |
|---|---|---|
| Toolbar (every page) | Data source badge, signal tower and machine state, backend connection, clock | — |
| Inspector (every page) | Machine badge and state sentence, WAIT blockers, live airspeed and stability, control mode, setpoint input with lock reason, system health, warnings | Event log (open), system diagnostics, drive and timing details |
| Overview | Measured airspeed (with setpoint or manual frequency), dynamic pressure, temperature, Reynolds number, 60 s flow graph with operating point (5 s mean, σ, min/max, stability, fan Hz), measurement recording | — |
| Aerodynamic Analysis > Overview | New-experiment card with numbered workflow (Prepare, Start acquisition, Run analysis, Show Cp distribution), results selector, key results, export | All experiment details, analysis settings, sampling/taps/simulation settings |
| Aerodynamic Analysis > Cp Distribution | Cp plot with surface toggles | Tap values table |
| Raw Data | Telemetry table, Pitot pressure and airspeed graphs | Complete incoming frame, all Pitot diagnostic fields |

## 8. Widget conventions

- Object names select style roles. Do not call `setStyleSheet()` on individual
  widgets; the only local stylesheet is `theme.input_stylesheet()` for operator
  numeric inputs (it protects them from inherited dark palettes).
- Buttons: `primaryButton` for the one main action of a card, default (bordered)
  for other actions, `plainButton` for low-emphasis actions (Refresh),
  `disclosureButton` for expand/collapse sections. In a step-by-step workflow
  (aerodynamic experiment) the next step gets `emphasis="primary"`.
- Command buttons that act on the machine stay disabled until fresh telemetry
  allows them; the label says what will happen ("Apply setpoint"), and a lock
  reason explains why a button is disabled.
- Inputs show the unit in the caption or placeholder and validate before a
  command is sent. Invalid input shows a `validationMessage` in words.
- Measured values and setpoints are visually distinct: measured values are
  large, read-only labels; setpoints are editable fields with an Apply button.
- Destructive or irreversible actions (Reset fan calibration, closing the HMI
  while a measurement is recording) ask for confirmation with the safe choice as
  default.
- Tables: read-only, row selection, alternating rows, header in caption style.
- Dynamic style changes use `set_dynamic_property()`, never repeated
  `unpolish()/polish()` calls.

## 9. Graph styling

Painted graphs (`FlowChart`, `AerodynamicPlot`, `FanCharacteristicPlot`,
`DynamicResponsePlot`) read colours and line widths from `theme.current()` at
paint time, so they follow a theme change without being recreated.

- Background `graph_background`, grid `graph_grid` (1 px), axis text
  `graph_axis_text` at `graph_px`.
- Series colours come from `graph_series` in order; the reference series (rolling
  mean, fitted model) uses `graph_reference`, dashed.
- Every axis has a label with its unit, for example "Airspeed [m/s]".
- Lines break at missing samples; graphs never interpolate across gaps or
  extrapolate beyond measured points.
- An empty graph shows a sentence ("Waiting for valid flow data"), not empty axes only.
- Graph colours are never status colours: a red graph line does not mean alarm.

## 10. Themes

Light and dark themes share the same tokens (`LIGHT_COLORS`, `DARK_COLORS`).
The operator selects the theme in Settings > General > Appearance; the choice is
stored per user in an INI file through `QSettings` (organisation `Avans`,
application `WindtunnelHMI`) and does not change the backend configuration.
Light is the default and recommended for bright laboratory lighting. Tests
redirect the settings path so they never touch the operator's setting.
The HMI sets its own palette explicitly, so the operating system's light or dark
mode never changes it unintentionally.

## 11. Thread communication

- The GUI runs in one thread. Backend HTTP calls go through `ApiClient`, which
  uses `QNetworkAccessManager` asynchronously: nothing blocks the GUI thread,
  and reply callbacks run in the GUI thread, so they may update widgets.
- Do not create `QThread`s or Python threads in the UI. Blocking work (ESP32
  communication, file I/O, analysis) belongs in the backend, which uses asyncio
  and `asyncio.to_thread`.
- Periodic work uses `QTimer`. Intervals come from `theme.Timing` (status poll
  100 ms, indicator 150 ms, clock 1 s) or the owning panel; a poll is skipped
  while the previous request is still pending (`poll_busy`, `loading`).
- Communication failures are shown, not hidden: the toolbar shows RECONNECTING,
  the tower shows UNKNOWN and command buttons lock.
- On close, `HMIWindow.closeEvent()` asks for confirmation while a measurement
  is recording (the recording itself continues in the backend), then stops all timers. Pending replies are owned
  by the window and are released with it. The backend process is stopped by the
  launcher that started it (`start_windows.py`, systemd on the Pi).

## 12. Performance requirements

The HMI must stay light enough for a Raspberry Pi.

- Do not recreate widgets on refresh; update text in place. Lists that must be
  rebuilt (event log) are rebuilt only when their content changed.
- Set text, styles and properties only when the value changed
  (`set_dynamic_property()`, compare before `setText` in hot paths).
- Update hidden pages only when they become visible, except for data that must
  be accumulated (graph history).
- Graph history is bounded (60 s) and stored once; painting reads it directly.
- No graphics effects, no per-frame stylesheet changes, no animation. The signal
  tower repaints only when a lamp changes.
- The poll interval and graph windows do not change the acquired or recorded
  data: recording happens in the backend independently of the display.

## 13. Checklist for HMI changes

1. Styling only through `theme.py` tokens and object names.
2. No backend or ESP32 communication inside a widget; use `ApiClient` callbacks.
3. Status shown as a word plus tone; stale data marked.
4. Units on every physical value.
5. Commands gated by fresh telemetry; no remote START or RESET.
6. HMI tests pass from `HMI/`:
   `python -m unittest discover -s ../archive/tests/HMI -t ../archive/tests/HMI`
   (set `QT_QPA_PLATFORM=offscreen` without a display), and `ruff check` is clean.
7. Hardware behaviour (real ESP32 telemetry, signal tower, Pi display) is
   verified on the bench before release; a passing offscreen test is not a
   hardware validation.
