"""Native Qt fan-characteristic calibration interface.

The local FastAPI backend owns calibration sequencing and ESP32 communication.
This widget never starts/resets the drive or performs real-time motor control.
Author: R.E. van Eekelen.
"""

import math
import re
from pathlib import Path
from urllib.parse import quote

from PySide6.QtCore import Qt
from PySide6.QtGui import QColor, QPainter, QPen
from PySide6.QtWidgets import (
    QComboBox,
    QDoubleSpinBox,
    QFileDialog,
    QFrame,
    QHBoxLayout,
    QLabel,
    QMessageBox,
    QProgressBar,
    QPushButton,
    QScrollArea,
    QTableWidget,
    QTableWidgetItem,
    QVBoxLayout,
    QWidget,
)

import theme
from native_components import Card, card_layout, text_label

FILES = (
    "calibration.json",
    "raw_samples.csv",
    "characteristic.csv",
    "inverse_lookup.csv",
    "dynamics.json",
    "dynamic_transitions.csv",
    "schedule.json",
)
SCHEDULE_COLUMNS = (
    "Operating m/s",
    "K (m/s)/Hz",
    "τ s",
    "L s",
    "R²",
    "K/τ unc. %",
    "L unc. s",
    "Kp Hz/(m/s)",
    "Ti s",
    "Ki Hz/m",
    "Schedule",
)
RUN_ID = re.compile(r"^[0-9]{8}T[0-9]{6}-[0-9a-f]{8}$")
# ESP32 trk_src values (FrequencyTrackingSource) and their operator text.
TRACKING_SOURCE_TEXT = {
    "NONE": "INACTIVE (no previous cycle)",
    "ACTUAL": "ACTIVE (actual V20 frequency)",
    "COMMAND": "FALLBACK (V20 feedback stale; limited command)",
}
# ESP32 run_phase values (RunPhase in TaskMessages.h) and their operator text.
RUN_PHASE_TEXT = {
    "STOPPED": "STOPPED",
    "STARTING_RUN_ACK": "STARTING (waiting for V20 RUN)",
    "STARTING_RAMP": "STARTING (V20 ramp to minimum running frequency)",
    "RUNNING": "RUNNING (10–50 Hz)",
    "STOPPING": "STOPPING (controlled V20 ramp-down)",
}


def number(value, places=2):
    try:
        value = float(value)
        return f"{value:.{places}f}" if math.isfinite(value) else "—"
    except (TypeError, ValueError):
        return "—"


def millimetres_text(value):
    """mm/s integer (or None) as m/s text."""
    return number(value / 1000, 2) if isinstance(value, (int, float)) else "—"


class FanCharacteristicPlot(QWidget):
    """Measured steady-state frequency versus filtered Pitot velocity."""

    def __init__(self, parent=None):
        super().__init__(parent)
        self.points = []
        self.setMinimumHeight(235)

    def set_points(self, points):
        filtered = []
        for point in points or []:
            try:
                hz, velocity = float(point["target_hz"]), float(point["mean_pv"])
            except (KeyError, TypeError, ValueError):
                continue
            if math.isfinite(hz) and math.isfinite(velocity) and hz >= 0 and velocity >= 0:
                filtered.append((hz, velocity))
        if filtered != self.points:
            self.points = filtered
            self.update()

    def paintEvent(self, event):
        super().paintEvent(event)
        colors, graph = theme.current().colors, theme.current().graph
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        rect = self.rect().adjusted(64, 28, -23, -42)
        if rect.width() < 10 or rect.height() < 10:
            return
        maximum = max([40.0] + [v for _, v in self.points])
        maximum = 5.0 * math.ceil(maximum / 5.0)
        painter.setPen(QColor(colors.graph_axis_text))
        painter.drawText(7, 19, "Airspeed (m/s)")
        for i in range(5):
            y = rect.top() + rect.height() * i / 4
            painter.setPen(QPen(QColor(colors.graph_grid), graph.line_width_grid))
            painter.drawLine(int(rect.left()), int(y), int(rect.right()), int(y))
            painter.setPen(QColor(colors.graph_axis_text))
            painter.drawText(
                3,
                int(y - 9),
                54,
                18,
                Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter,
                f"{maximum * (1 - i / 4):.0f}",
            )
        for i in range(6):
            x = rect.left() + rect.width() * i / 5
            painter.setPen(QPen(QColor(colors.graph_grid), graph.line_width_grid))
            painter.drawLine(int(x), int(rect.top()), int(x), int(rect.bottom()))
            painter.setPen(QColor(colors.graph_axis_text))
            painter.drawText(int(x - 15), int(rect.bottom() + 10), 30, 20, Qt.AlignmentFlag.AlignCenter, str(i * 10))
        painter.drawText(
            int(rect.right() - 105), self.height() - 4, 105, 18, Qt.AlignmentFlag.AlignRight, "Frequency (Hz)"
        )
        if not self.points:
            painter.drawText(rect, Qt.AlignmentFlag.AlignCenter, "No completed calibration points")
            return
        coords = [
            (rect.left() + hz / 50 * rect.width(), rect.bottom() - velocity / maximum * rect.height())
            for hz, velocity in self.points
        ]
        painter.setPen(QPen(QColor(colors.graph_series[0]), graph.line_width_primary))
        for a, b in zip(coords, coords[1:], strict=False):
            painter.drawLine(int(a[0]), int(a[1]), int(b[0]), int(b[1]))
        painter.setBrush(QColor(colors.graph_series[0]))
        for x, y in coords:
            painter.drawEllipse(int(x - 3), int(y - 3), 6, 6)


class DynamicResponsePlot(QWidget):
    """Time series, with separate airspeed and measured-frequency panels."""

    def __init__(self, parent=None):
        super().__init__(parent)
        self.transition = {}
        self.setMinimumHeight(370)

    def set_transition(self, transition):
        self.transition = transition
        self.update()

    def paintEvent(self, event):
        super().paintEvent(event)
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        colors, graph = theme.current().colors, theme.current().graph
        measured, model, simulated = colors.graph_series[0], colors.graph_series[1], colors.graph_series[2]
        trace = self.transition.get("trace", [])
        simulation = self.transition.get("simulation", {}).get("trace", [])
        painter.setPen(QColor(colors.text_primary))
        painter.drawText(12, 19, "Measured airspeed (red), fitted model (blue), unit-step simulation (teal)")
        if not trace:
            painter.drawText(20, 65, "No identifiable dynamic transition available")
            return
        panels = (
            (
                35,
                140,
                ((trace, "measured_ms", measured), (trace, "model_ms", model), (simulation, "airspeed_ms", simulated)),
                "m/s",
            ),
            (215, 110, ((trace, "actual_hz", measured), (simulation, "actual_hz", simulated)), "Hz"),
        )
        for top, height, series, unit in panels:
            maximum = max(1.0, *(float(row.get(key, 0)) for data, key, _ in series for row in data))
            end = max(1.0, *(float(row["time_s"]) for data, _, _ in series for row in data))
            left, width = 58, max(10, self.width() - 80)
            painter.setPen(QColor(colors.graph_axis_text))
            painter.drawText(5, top + 12, f"{maximum:.1f}")
            painter.drawText(5, top + height, f"0 {unit}")
            painter.drawText(left, top + height + 20, "0")
            painter.drawText(left, top + height + 4, width, 20, Qt.AlignmentFlag.AlignHCenter, "Time (s)")
            painter.drawText(left, top + height + 4, width, 20, Qt.AlignmentFlag.AlignRight, f"{end:.1f}")
            painter.drawRect(left, top, width, height)
            for data, key, color in series:
                painter.setPen(QPen(QColor(color), graph.line_width_secondary))
                for a, b in zip(data, data[1:], strict=False):
                    painter.drawLine(
                        int(left + float(a['time_s']) / end * width),
                        int(top + height - float(a[key]) / maximum * height),
                        int(left + float(b['time_s']) / end * width),
                        int(top + height - float(b[key]) / maximum * height),
                    )


class ScheduleGainPlot(QWidget):
    """Kp and Ti versus scheduling airspeed at the identified operating points."""

    def __init__(self, parent=None):
        super().__init__(parent)
        self.gains = []
        self.setMinimumHeight(260)

    def set_gains(self, gains):
        filtered = []
        for row in gains or []:
            try:
                values = (float(row["airspeed_ms"]), float(row["kp_hz_per_mps"]), float(row["ti_s"]))
            except (KeyError, TypeError, ValueError):
                continue
            if all(math.isfinite(v) for v in values):
                filtered.append(values)
        if filtered != self.gains:
            self.gains = filtered
            self.update()

    def paintEvent(self, event):
        super().paintEvent(event)
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        colors, graph = theme.current().colors, theme.current().graph
        painter.setPen(QColor(colors.text_primary))
        painter.drawText(12, 19, "Scheduled gains between the validated operating points (no extrapolation)")
        if len(self.gains) < 2:
            painter.setPen(QColor(colors.graph_axis_text))
            painter.drawText(20, 60, "No valid candidate schedule")
            return
        low, high = self.gains[0][0], self.gains[-1][0]
        span = max(high - low, 1e-6)
        left, width = 64, max(10, self.width() - 90)
        for top, height, column, label, color in (
            (35, 85, 1, "Kp Hz/(m/s)", colors.graph_series[0]),
            (150, 85, 2, "Ti s", colors.graph_series[1]),
        ):
            maximum = max(row[column] for row in self.gains) * 1.1
            painter.setPen(QColor(colors.graph_axis_text))
            painter.drawText(5, top + 12, f"{maximum:.2f}")
            painter.drawText(5, top + height, "0")
            painter.drawText(left + 6, top + 14, label)
            painter.setPen(QPen(QColor(colors.graph_grid), graph.line_width_grid))
            painter.drawRect(left, top, width, height)
            coords = [
                (left + (row[0] - low) / span * width, top + height - row[column] / maximum * height)
                for row in self.gains
            ]
            painter.setPen(QPen(QColor(color), graph.line_width_primary))
            for a, b in zip(coords, coords[1:], strict=False):
                painter.drawLine(int(a[0]), int(a[1]), int(b[0]), int(b[1]))
            painter.setBrush(QColor(color))
            for x, y in coords:
                painter.drawEllipse(int(x - 3), int(y - 3), 6, 6)
        painter.setPen(QColor(colors.graph_axis_text))
        painter.drawText(left, 240, f"{low:.2f}")
        painter.drawText(left, 242, width, 18, Qt.AlignmentFlag.AlignHCenter, "Scheduling airspeed (m/s)")
        painter.drawText(left, 242, width, 18, Qt.AlignmentFlag.AlignRight, f"{high:.2f}")


class CalibrationPanel(QWidget):
    """Settings > Calibration. All control actions are backend API calls."""

    def __init__(self, hmi):
        super().__init__(hmi)
        self.hmi = hmi
        self.snapshot = {}
        self.runs = []
        self._request_pending = False
        self._runs_pending = False
        self._last_results = None
        self.schedule_view = {}
        self._build()
        self.refresh_runs()

    def _card(self, layout, heading):
        card = Card()
        content = card_layout(card)
        content.addWidget(text_label(heading, "sectionTitle"))
        layout.addWidget(card)
        return content

    def _spin(self, layout, label, low, high, value, decimals=1):
        cell = QVBoxLayout()
        cell.addWidget(text_label(label, "fieldLabel"))
        spin = QDoubleSpinBox()
        spin.setRange(low, high)
        spin.setValue(value)
        spin.setDecimals(decimals)
        spin.setSingleStep(1.0)
        spin.setSuffix(" s" if "duration" in label.lower() or "window" in label.lower() else " Hz")
        cell.addWidget(spin)
        layout.addLayout(cell)
        return spin

    def _build(self):
        outer = QVBoxLayout(self)
        outer.setContentsMargins(0, 0, 0, 0)
        view = QScrollArea()
        view.setWidgetResizable(True)
        view.setFrameShape(QFrame.Shape.NoFrame)
        body = QWidget()
        self.content = QVBoxLayout(body)
        spacing = theme.current().spacing
        self.content.setContentsMargins(spacing.xs, spacing.md, spacing.xs, spacing.xs)
        self.content.setSpacing(spacing.md)
        intro = text_label(
            "Uses the ESP32's existing MANUAL frequency trajectory and filtered Pitot airspeed. "
            "Physical START and STOP are required; the HMI never starts or resets the motor.",
            "secondaryText",
            wrap=True,
        )
        self.content.addWidget(intro)

        status = self._card(self.content, "Active ESP32 calibration")
        self.source_label = QLabel("ESP32 status not yet verified")
        self.source_label.setWordWrap(True)
        status.addWidget(self.source_label)

        controller = self._card(self.content, "Active ESP32 frequency controller")
        controller.addWidget(
            text_label(
                "Reported by the ESP32. The ESP32 calculates these gains itself; the HMI never sends gains.",
                "secondaryText",
                wrap=True,
            )
        )
        self.controller_label = QLabel("ESP32 status not yet verified")
        self.controller_label.setWordWrap(True)
        controller.addWidget(self.controller_label)

        configuration = self._card(self.content, "Measurement configuration")
        row = QHBoxLayout()
        self.start_hz = self._spin(row, "Start frequency", 0.001, 50, 10)
        self.end_hz = self._spin(row, "End frequency", 0.001, 50, 50)
        self.step_hz = self._spin(row, "Frequency step", 0.001, 50, 5)
        configuration.addLayout(row)
        row = QHBoxLayout()
        self.average_s = self._spin(row, "Average duration", 5, 60, 5)
        self.window_s = self._spin(row, "Stability window", 3, 30, 3)
        self.min_dwell_s = self._spin(row, "Minimum dwell duration", 0, 120, 20)
        configuration.addLayout(row)
        filter_note = QLabel(
            "Pitot uses the current 1 Hz default pressure filter, or the "
            "confirmed value from Settings > General. Filter and air density "
            "remain fixed while calibrating."
        )
        filter_note.setWordWrap(True)
        filter_note.setObjectName("footnote")
        configuration.addWidget(filter_note)
        buttons = QHBoxLayout()
        self.prepare_button = QPushButton("Prepare Calibration")
        self.prepare_button.setObjectName("primaryButton")
        self.prepare_button.clicked.connect(self.prepare)
        self.cancel_button = QPushButton("Cancel Calibration")
        self.cancel_button.clicked.connect(self.cancel)
        buttons.addWidget(self.prepare_button)
        buttons.addWidget(self.cancel_button)
        buttons.addStretch(1)
        configuration.addLayout(buttons)

        current = self._card(self.content, "Calibration progress")
        self.state_label = QLabel("IDLE")
        self.state_label.setWordWrap(True)
        current.addWidget(self.state_label)
        self.progress = QProgressBar()
        self.progress.setRange(0, 100)
        current.addWidget(self.progress)
        self.live_label = QLabel("Waiting for ESP32 telemetry")
        self.live_label.setWordWrap(True)
        current.addWidget(self.live_label)
        self.stability_label = QLabel("Stability: not available")
        current.addWidget(self.stability_label)

        results = self._card(self.content, "Measured fan characteristic")
        self.plot = FanCharacteristicPlot(self)
        results.addWidget(self.plot)
        self.results_table = QTableWidget(0, 5)
        self.results_table.setHorizontalHeaderLabels(
            ("Requested Hz", "Actual V20 Hz", "Mean m/s", "Std m/s", "Samples")
        )
        self.results_table.horizontalHeader().setStretchLastSection(True)
        self.results_table.setMinimumHeight(235)
        results.addWidget(self.results_table)
        row = QHBoxLayout()
        self.deploy_button = QPushButton("Save & Activate Calibration")
        self.deploy_button.setObjectName("primaryButton")
        self.deploy_button.clicked.connect(self.deploy)
        self.reset_button = QPushButton("Reset Fan Calibration")
        self.reset_button.clicked.connect(self.reset)
        row.addWidget(self.deploy_button)
        row.addWidget(self.reset_button)
        row.addStretch(1)
        results.addLayout(row)

        history = self._card(self.content, "Calibration history and export")
        row = QHBoxLayout()
        self.run_select = QComboBox()
        self.run_select.setMinimumWidth(280)
        self.run_select.currentIndexChanged.connect(self._selection_changed)
        row.addWidget(self.run_select, 1)
        self.refresh_button = QPushButton("Refresh runs")
        self.refresh_button.clicked.connect(self.refresh_runs)
        row.addWidget(self.refresh_button)
        history.addLayout(row)

        dynamics = self._card(self.content, "Dynamic response and candidate ISA PI")
        self.lambda_s = QDoubleSpinBox()
        self.lambda_s.setRange(0.05, 60)
        self.lambda_s.setDecimals(2)
        self.lambda_s.setValue(2.0)  # ESP32 FREQUENCY_MODEL_LAMBDA_S
        self.lambda_s.setSuffix(" s")
        self.lambda_s.editingFinished.connect(self.refresh_dynamics)
        dynamics.addWidget(text_label("SIMC lambda (candidate tuning; stored on approval)", "fieldLabel"))
        dynamics.addWidget(self.lambda_s)
        self.transition_select = QComboBox()
        self.transition_select.currentIndexChanged.connect(self.show_dynamic_transition)
        dynamics.addWidget(self.transition_select)
        self.dynamics_detail = QLabel("Select a saved run to inspect dynamic response")
        self.dynamics_detail.setWordWrap(True)
        dynamics.addWidget(self.dynamics_detail)
        self.dynamic_plot = DynamicResponsePlot(self)
        dynamics.addWidget(self.dynamic_plot)
        row = QHBoxLayout()
        for filename, title in (("dynamics.json", "Dynamics JSON"), ("dynamic_transitions.csv", "Transitions CSV")):
            button = QPushButton(title)
            button.clicked.connect(lambda checked=False, name=filename: self.download(name))
            row.addWidget(button)
        dynamics.addLayout(row)

        schedule = self._card(self.content, "Gain schedule: candidate, approved and active")
        schedule.addWidget(
            text_label(
                "Candidate: calculated from the selected run and lambda. Approved: stored on this HMI. "
                "Active: reported by the ESP32. Transfer with Save & Activate; AUTO frequency control "
                "stays blocked until the active schedule is commissioned.",
                "secondaryText",
                wrap=True,
            )
        )
        self.schedule_label = QLabel("Select a completed run to calculate a candidate schedule")
        self.schedule_label.setWordWrap(True)
        schedule.addWidget(self.schedule_label)
        self.schedule_table = QTableWidget(0, len(SCHEDULE_COLUMNS))
        self.schedule_table.setHorizontalHeaderLabels(SCHEDULE_COLUMNS)
        self.schedule_table.horizontalHeader().setStretchLastSection(True)
        self.schedule_table.setMinimumHeight(220)
        schedule.addWidget(self.schedule_table)
        self.schedule_plot = ScheduleGainPlot(self)
        schedule.addWidget(self.schedule_plot)
        row = QHBoxLayout()
        self.approve_button = QPushButton("Approve candidate schedule")
        self.approve_button.clicked.connect(self.approve_schedule)
        self.commission_button = QPushButton("Mark active schedule commissioned")
        self.commission_button.clicked.connect(self.commission_schedule)
        schedule_download = QPushButton("Schedule JSON")
        schedule_download.clicked.connect(lambda checked=False: self.download("schedule.json"))
        row.addWidget(self.approve_button)
        row.addWidget(self.commission_button)
        row.addWidget(schedule_download)
        row.addStretch(1)
        schedule.addLayout(row)
        self.history_detail = QLabel("No calibration runs loaded")
        self.history_detail.setWordWrap(True)
        history.addWidget(self.history_detail)
        row = QHBoxLayout()
        for filename, title in (
            ("calibration.json", "Metadata JSON"),
            ("raw_samples.csv", "Raw CSV"),
            ("characteristic.csv", "Characteristic CSV"),
            ("inverse_lookup.csv", "Inverse lookup CSV"),
        ):
            button = QPushButton(title)
            button.clicked.connect(lambda checked=False, name=filename: self.download(name))
            row.addWidget(button)
        history.addLayout(row)

        self.message = QLabel("")
        self.message.setWordWrap(True)
        self.message.setObjectName("footnote")
        self.content.addWidget(self.message)
        self.content.addStretch(1)
        view.setWidget(body)
        outer.addWidget(view)
        self.render({})

    def _report(self, text):
        self.message.setText(str(text))
        if hasattr(self.hmi, "_show_error"):
            self.hmi._show_error(str(text))

    def _post(self, path, body=None, success=None):
        if self._request_pending:
            return
        self._request_pending = True
        self._update_controls()

        def done(data, error):
            self._request_pending = False
            if error:
                self._report(error)
            else:
                self.message.setText(success or "Request accepted")
                if isinstance(data, dict) and "state" in data and "points" in data:
                    self.render(data)
            self._update_controls()
            self.refresh_status()
            self.refresh_runs()

        self.hmi._post("calibration/fan/" + path, body or {}, done)

    def set_defaults(self, defaults, config):
        self.start_hz.setRange(float(config["min_manual_frequency_hz"]), float(config["max_manual_frequency_hz"]))
        self.end_hz.setRange(float(config["min_manual_frequency_hz"]), float(config["max_manual_frequency_hz"]))
        self.step_hz.setMaximum(float(config["max_manual_frequency_hz"]))
        for key, spin in (
            ("start_hz", self.start_hz),
            ("end_hz", self.end_hz),
            ("step_hz", self.step_hz),
            ("average_s", self.average_s),
            ("window_s", self.window_s),
            ("min_dwell_s", self.min_dwell_s),
        ):
            if key in defaults:  # An older backend may not report min_dwell_s.
                spin.setValue(float(defaults[key]))

    def _configuration(self):
        return {
            "start_hz": self.start_hz.value(),
            "end_hz": self.end_hz.value(),
            "step_hz": self.step_hz.value(),
            "average_s": self.average_s.value(),
            "window_s": self.window_s.value(),
            "min_dwell_s": self.min_dwell_s.value(),
        }

    def prepare(self):
        values = self._configuration()
        count = (values["end_hz"] - values["start_hz"]) / values["step_hz"]
        if not (1 <= count <= 31 and math.isclose(count, round(count), abs_tol=1e-6)):
            self._report("Select 2–32 evenly spaced frequencies, including both endpoints.")
            return
        self._post("prepare", values, "Prepared: wait for ARMED, then press physical START")

    def cancel(self):
        self._post("cancel", {}, "Calibration cancelled; use physical STOP when required")

    def deploy(self):
        identifier = self.run_select.currentData() or self.snapshot.get("run_id")
        if not identifier or not RUN_ID.fullmatch(str(identifier)):
            self._report("Select a completed calibration before activation.")
            return
        run = next((r for r in self.runs if r.get("id") == identifier), {})
        if run and run.get("completion_status") != "COMPLETED":
            self._report("Only a completed calibration can be activated.")
            return
        self._post(f"runs/{quote(identifier, safe='')}/deploy", {}, "ESP32 calibration activated and verified")

    def reset(self):
        result = QMessageBox.question(
            self,
            "Reset fan calibration",
            "Remove the active fan characteristic and restore the DEFAULT calculated motor model?\n"
            "Historical measurement files will be preserved.",
            QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
            QMessageBox.StandardButton.No,
        )
        if result == QMessageBox.StandardButton.Yes:
            self._post("reset", {}, "ESP32 calibration reset; DEFAULT model selected")

    def refresh_status(self):
        if not self.isVisible():
            return
        self.hmi._get(
            "calibration/fan/status",
            lambda data, error: self.render(data) if not error else self.message.setText(str(error)),
        )

    def refresh_runs(self):
        if self._runs_pending:
            return
        self._runs_pending = True

        def done(data, error):
            self._runs_pending = False
            if error:
                self.message.setText(f"Could not load calibration history: {error}")
                return
            if not isinstance(data, list):
                self.message.setText("Invalid calibration history response")
                return
            self.runs = data
            previous = self.run_select.currentData()
            self.run_select.blockSignals(True)
            self.run_select.clear()
            for run in data:
                identifier = run.get("id", "")
                if RUN_ID.fullmatch(identifier):
                    self.run_select.addItem(
                        f"{run.get('timestamp', 'Unknown date')} · "
                        f"{run.get('completion_status', 'UNKNOWN')} · "
                        f"{run.get('deployment_status', 'NOT DEPLOYED')}",
                        identifier,
                    )
            if previous:
                index = self.run_select.findData(previous)
                if index >= 0:
                    self.run_select.setCurrentIndex(index)
            self.run_select.blockSignals(False)
            self._selection_changed()
            self._update_controls()
            self.render(self.snapshot)

        self.hmi._get("calibration/fan/runs", done)

    def _selection_changed(self, *args):
        identifier = self.run_select.currentData()
        run = next((r for r in self.runs if r.get("id") == identifier), None)
        self.history_detail.setText(
            f"Run: {identifier}\n"
            f"Status: {run.get('completion_status', 'UNKNOWN')} · "
            f"Deployment: {run.get('deployment_status', 'UNKNOWN')} · "
            f"CRC32: {run.get('crc32', '—')}\n"
            f"Filter: {number(run.get('filter_hz'), 1)} Hz · "
            f"Density: {number(run.get('air_density'), 3)} kg/m³"
            if run
            else "No calibration runs available"
        )
        self._update_controls()
        self.refresh_dynamics()

    def refresh_dynamics(self):
        identifier = self.run_select.currentData()
        if not identifier or not RUN_ID.fullmatch(identifier):
            self.dynamic_transitions = []
            self.transition_select.clear()
            self.show_dynamic_transition()
            return
        requested_lambda = self.lambda_s.value()

        def done(data, error):
            if self.run_select.currentData() != identifier or self.lambda_s.value() != requested_lambda:
                return
            self.dynamic_transitions = data.get("transitions", []) if not error and isinstance(data, dict) else []
            self.transition_select.blockSignals(True)
            self.transition_select.clear()
            for item in self.dynamic_transitions:
                self.transition_select.addItem(f"{number(item.get('target_hz'))} Hz · {item.get('status')}")
            self.transition_select.blockSignals(False)
            self.show_dynamic_transition()
            self.show_schedule()
            if error:
                self.dynamics_detail.setText("Dynamics unavailable for this historical run: " + str(error))

        self.hmi._get(f"calibration/fan/runs/{identifier}/dynamics?lambda_s={requested_lambda}", done)
        self.refresh_schedule()

    def refresh_schedule(self):
        identifier = self.run_select.currentData()
        if not identifier or not RUN_ID.fullmatch(identifier):
            self.schedule_view = {}
            self.show_schedule()
            return
        requested_lambda = self.lambda_s.value()

        def done(data, error):
            if self.run_select.currentData() != identifier or self.lambda_s.value() != requested_lambda:
                return
            self.schedule_view = data if not error and isinstance(data, dict) else {}
            self.show_schedule(error)

        self.hmi._get(f"calibration/fan/runs/{identifier}/schedule?lambda_s={requested_lambda}", done)

    def show_schedule(self, error=None):
        view = self.schedule_view or {}
        candidate = view.get("candidate") or {}
        approved = view.get("approved")
        active = view.get("active") or {}
        if error:
            self.schedule_label.setText("Gain schedule unavailable: " + str(error))
        else:
            lines = [
                f"Candidate: {candidate.get('status', '—')} · λ = {number(candidate.get('lambda_s'), 2)} s · "
                f"range {millimetres_text(candidate.get('range_min_mmps'))}–"
                f"{millimetres_text(candidate.get('range_max_mmps'))} m/s · "
                f"CRC32 {candidate.get('crc32') or '—'}"
                + (f" · {candidate.get('message')}" if candidate.get("status") != "CANDIDATE" else ""),
                (
                    f"Approved: YES · λ = {number(approved.get('lambda_s'), 2)} s · CRC32 {approved.get('crc32')} · "
                    f"transfer {approved.get('deployment_status', '—')} · "
                    f"commissioning {approved.get('commissioning_status', '—')}"
                    if approved
                    else "Approved: NO (nothing approved for this run)"
                ),
                "Active on ESP32: "
                + (
                    "THIS APPROVED SCHEDULE"
                    if active.get("matches_approved")
                    else f"another configuration (format {active.get('cal_version', '—')}, "
                    f"CRC32 {active.get('cal_crc', '—')})"
                )
                + f" · commissioned {'YES' if active.get('cal_commissioned') == 1 else 'NO'}",
            ]
            self.schedule_label.setText("\n".join(lines))
        transitions = {t.get("segment"): t for t in getattr(self, "dynamic_transitions", [])}
        gains = {g["segment"]: g for g in candidate.get("gains", [])}
        segments = candidate.get("segments", [])
        self.schedule_table.setRowCount(len(segments))
        for row, entry in enumerate(segments):
            item = transitions.get(entry["segment"], {})
            gain = gains.get(entry["segment"], {})
            values = (
                number(item.get("operating_airspeed_ms"), 2),
                number(item.get("K_ms_per_hz"), 4),
                number(item.get("tau_s"), 3),
                number(item.get("L_s"), 3),
                number(item.get("r2"), 3),
                number(100 * item["relative_uncertainty"], 1) if item.get("relative_uncertainty") is not None else "—",
                number(item.get("L_uncertainty_s"), 3),
                number(gain.get("kp_hz_per_mps"), 4),
                number(gain.get("ti_s"), 3),
                number(gain.get("ki_hz_per_m"), 4),
                "Included" if entry.get("included") else "Excluded: " + "; ".join(entry.get("reasons", [])),
            )
            for col, value in enumerate(values):
                self.schedule_table.setItem(row, col, QTableWidgetItem(value))
        self.schedule_plot.set_gains(candidate.get("gains", []))
        self._update_controls()

    def approve_schedule(self):
        identifier = self.run_select.currentData()
        candidate = (self.schedule_view or {}).get("candidate") or {}
        if not identifier or candidate.get("status") != "CANDIDATE":
            self._report("No valid candidate schedule to approve.")
            return
        result = QMessageBox.question(
            self,
            "Approve gain schedule",
            f"Approve this candidate (λ = {candidate.get('lambda_s')} s, "
            f"{len(candidate.get('models', []))} operating points, CRC32 {candidate.get('crc32')})?\n"
            "Approval only stores it on the HMI; it is transferred with Save & Activate "
            "and must still be commissioned on hardware.",
            QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
            QMessageBox.StandardButton.No,
        )
        if result == QMessageBox.StandardButton.Yes:
            self._post(
                f"runs/{quote(identifier, safe='')}/schedule/approve",
                {"lambda_s": self.lambda_s.value()},
                "Gain schedule approved on the HMI (not yet transferred)",
            )

    def commission_schedule(self):
        identifier = self.run_select.currentData()
        approved = (self.schedule_view or {}).get("approved") or {}
        if not identifier or not approved or not (self.schedule_view.get("active") or {}).get("matches_approved"):
            self._report("The approved schedule must be the active ESP32 configuration first.")
            return
        result = QMessageBox.warning(
            self,
            "Commission gain schedule",
            f"Mark schedule CRC32 {approved.get('crc32')} as commissioned?\n\n"
            "Only confirm after every commissioning test in docs/control/GAIN-SCHEDULING.md "
            "passed on the real tunnel. This enables AUTO frequency control with this schedule.",
            QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
            QMessageBox.StandardButton.No,
        )
        if result == QMessageBox.StandardButton.Yes:
            self._post(
                f"runs/{quote(identifier, safe='')}/schedule/commission",
                {"crc32": approved.get("crc32")},
                "Gain schedule commissioned and verified on the ESP32",
            )

    def show_dynamic_transition(self, *args):
        index = self.transition_select.currentIndex()
        items = getattr(self, "dynamic_transitions", [])
        item = items[index] if 0 <= index < len(items) else {}
        pi = item.get("candidate_pi", {})
        self.dynamics_detail.setText(
            f"K={number(item.get('K_ms_per_hz'), 4)} (m/s)/Hz · tau={number(item.get('tau_s'), 4)} s · "
            f"L={number(item.get('L_s'), 4)} s\n"
            f"RMSE={number(item.get('rmse_ms'), 4)} m/s · R²={number(item.get('r2'), 4)} · "
            f"Completeness={number(100 * item.get('data_completeness', 0), 1)}%\n"
            f"Candidate Kp={number(pi.get('kp'), 4)} Hz/(m/s) · Ti={number(pi.get('ti_s'), 4)} s\n"
            f"Simulation final error={number(item.get('simulation', {}).get('final_error_ms'), 4)} m/s\n"
            + "\n".join(item.get("warnings", []))
            + "\nUncommissioned. No controller gains are sent to the ESP32."
        )
        self.dynamic_plot.set_transition(item)

    def download(self, filename):
        identifier = self.run_select.currentData()
        if filename not in FILES or not identifier or not RUN_ID.fullmatch(identifier):
            self._report("Select a calibration run before downloading files.")
            return
        extension = "JSON (*.json)" if filename.endswith(".json") else "CSV (*.csv)"
        destination, _ = QFileDialog.getSaveFileName(
            self,
            "Export fan calibration",
            str(Path.home() / f"{identifier}_{filename}"),
            extension,
        )
        if not destination:
            return

        def done(error):
            if error:
                self._report(f"Calibration download failed: {error}")
            else:
                self.message.setText(f"Saved calibration file: {destination}")

        self.hmi.api.download(
            f"calibration/fan/runs/{quote(identifier, safe='')}/files/{quote(filename, safe='')}", destination, done
        )

    def _update_controls(self):
        active = bool(self.snapshot.get("active"))
        state = self.snapshot.get("state", "IDLE")
        disabled = active or self._request_pending
        for spin in (self.start_hz, self.end_hz, self.step_hz, self.average_s, self.window_s, self.min_dwell_s):
            spin.setEnabled(not disabled)
        self.prepare_button.setEnabled(not disabled)
        self.cancel_button.setEnabled(active and not self._request_pending)
        self.reset_button.setEnabled(not disabled)
        selected_id = self.run_select.currentData()
        selected = next((r for r in self.runs if r.get("id") == selected_id), {})
        self.deploy_button.setEnabled(
            not disabled
            and (
                selected.get("completion_status") == "COMPLETED"
                or (not selected_id and state == "COMPLETED" and bool(self.snapshot.get("run_id")))
            )
        )
        view = getattr(self, "schedule_view", {}) or {}
        self.approve_button.setEnabled(not disabled and (view.get("candidate") or {}).get("status") == "CANDIDATE")
        self.commission_button.setEnabled(
            not disabled
            and bool(view.get("approved"))
            and bool((view.get("active") or {}).get("matches_approved"))
            and (view.get("active") or {}).get("cal_commissioned") != 1
        )

    def render(self, status):
        if not isinstance(status, dict):
            return
        self.snapshot = status
        esp = status.get("esp32") or {}
        source = esp.get("cal_source", "UNKNOWN")
        stale = esp.get("stale", True) or not esp.get("connected", False)
        valid = bool(esp.get("cal_valid") == 1)
        crc = esp.get("cal_crc")
        verified = (
            next(
                (r for r in self.runs if r.get("deployment_status") == "VERIFIED" and r.get("crc32") == crc),
                None,
            )
            if valid and not stale
            else None
        )
        self.source_label.setText(
            "ESP32 disconnected or telemetry stale; calibration source unknown."
            if stale
            else f"Source: {source} · Valid: {'YES' if valid else 'NO'} · "
            f"Version: {esp.get('cal_version', '—')} · "
            f"Points: {esp.get('cal_points', '—')} · "
            f"CRC32: {crc if crc is not None else '—'} · "
            f"Saved: {verified.get('timestamp', '—') if verified else 'unverified'}"
        )
        if stale:
            self.controller_label.setText("ESP32 disconnected or telemetry stale; controller state unknown.")
        else:
            self.controller_label.setText(
                f"Gain schedule: {'VALID' if esp.get('cal_schedule_valid') == 1 else 'NOT AVAILABLE'} · "
                f"commissioned: {'YES' if esp.get('cal_commissioned') == 1 else 'NO'} · "
                f"{esp.get('cal_models', '—')} operating points · "
                f"range {number(esp.get('cal_range_min_mps'), 2)}–{number(esp.get('cal_range_max_mps'), 2)} m/s · "
                f"λ = {number((esp.get('cal_lambda_ms') or 0) / 1000, 2)} s\n"
                f"Controller: {'ACTIVE' if esp.get('sched_active') == 1 else 'INACTIVE'} · "
                f"{'IN RANGE' if esp.get('sched_in_range') == 1 else 'FEEDFORWARD ONLY (outside range)'} · "
                f"scheduling point {number(esp.get('sched_airspeed_mps'), 2)} m/s\n"
                f"Kp = {number(esp.get('kp_hz_per_mps'), 4)} Hz/(m/s) · "
                f"Ki = {number(esp.get('ki_hz_per_m'), 4)} Hz/m · Ti = {number(esp.get('ti_s'), 3)} s\n"
                f"Run phase: {RUN_PHASE_TEXT.get(esp.get('run_phase'), 'UNKNOWN')} · "
                f"setpoint requested {number(esp.get('sp'), 2)} m/s → effective "
                f"{number(esp.get('sp_effective'), 2)} m/s"
                f"{' (LIMITED to calibrated range)' if esp.get('sp_limited') == 1 else ''} · "
                f"measured {number(esp.get('pv'), 2)} m/s\n"
                f"Feedforward {number(esp.get('ff_hz'), 2)} Hz + PI {number(esp.get('pi_hz'), 2)} Hz → "
                f"unrestricted {number(esp.get('unlimited_hz'), 2)} Hz → "
                f"limited {number(esp.get('applied_hz'), 2)} Hz "
                f"(band {number(esp.get('freq_min_hz'), 1)}–{number(esp.get('freq_max_hz'), 1)} Hz) · "
                f"actual V20 {number(esp.get('actual_hz'), 2)} Hz\n"
                f"PI active: {'YES' if esp.get('pi_active') == 1 else 'NO'} · "
                f"error {number(esp.get('err_mps'), 3)} m/s · P {number(esp.get('p_hz'), 2)} Hz · "
                f"I {number(esp.get('i_hz'), 2)} Hz\n"
                f"Tracking anti-windup: {TRACKING_SOURCE_TEXT.get(esp.get('trk_src'), 'UNKNOWN')} · "
                f"tracking error {number(esp.get('trk_err_hz'), 3)} Hz · "
                f"V20 feedback age {esp.get('v20_age_ms', '—')} ms · "
                f"command saturated: {'YES' if esp.get('cmd_saturated') == 1 else 'NO'}"
            )
        state = status.get("state", "IDLE")
        index = status.get("index", 0)
        total = status.get("total", 0)
        self.state_label.setText(f"{state} · point {index}/{total} · {status.get('message', '')}")
        self.progress.setValue(max(0, min(100, int(status.get("progress") or 0))))
        self.live_label.setText(
            f"Requested: {number(status.get('target_hz'), 2)} Hz · "
            f"Applied: {number(esp.get('applied_hz'), 2)} Hz · "
            f"Actual V20: {number(esp.get('actual_hz'), 2)} Hz · "
            f"Pitot: {number(esp.get('pv'), 3)} m/s"
        )
        stability = status.get("stability") or {}
        self.stability_label.setText(
            f"Stability: σ = {number(stability.get('std'), 3)} m/s · trend = {number(stability.get('trend'), 3)} m/s²"
        )
        points = status.get("points") or []
        self.plot.set_points(points)
        signature = repr(points)
        if signature != self._last_results:
            self._last_results = signature
            self.results_table.setRowCount(len(points))
            for row, point in enumerate(points):
                values = (
                    number(point.get("target_hz"), 2),
                    number(point.get("mean_actual_hz"), 2),
                    number(point.get("mean_pv"), 3),
                    number(point.get("std_pv"), 3),
                    str(point.get("samples", "—")),
                )
                for col, value in enumerate(values):
                    self.results_table.setItem(row, col, QTableWidgetItem(value))
        self._update_controls()
