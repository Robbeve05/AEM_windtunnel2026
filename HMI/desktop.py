"""Native PySide6 operator interface of the Avans wind tunnel.

The window shows the state reported by the ESP32 (through the local FastAPI
backend) and sends operator requests to that backend. It never drives
safety-relevant outputs: physical START, STOP and RESET remain on the machine,
and every command button is enabled only from fresh ESP32 telemetry.

Styling comes exclusively from ``theme.py``; see HMI_DESIGN_STANDARD.md.
"""

import json
import math
import re
import sys
import time
from datetime import datetime
from pathlib import Path

from PySide6.QtCore import QEvent, QPointF, QRegularExpression, QSettings, QSize, Qt, QTimer
from PySide6.QtGui import QColor, QPainter, QPen, QRegularExpressionValidator
from PySide6.QtSvgWidgets import QSvgWidget
from PySide6.QtWidgets import (
    QApplication,
    QCheckBox,
    QComboBox,
    QDialog,
    QDoubleSpinBox,
    QFileDialog,
    QFrame,
    QGridLayout,
    QHBoxLayout,
    QHeaderView,
    QLineEdit,
    QMainWindow,
    QMessageBox,
    QPlainTextEdit,
    QProgressBar,
    QPushButton,
    QScrollArea,
    QSizePolicy,
    QSpinBox,
    QSplitter,
    QStackedWidget,
    QTableWidget,
    QTableWidgetItem,
    QTabWidget,
    QVBoxLayout,
    QWidget,
)

import theme
from api_client import ApiClient
from backend.esp32 import can_select_mode, status_indication, wait_diagnostics
from backend.models import Config
from native_aerodynamics import AerodynamicAnalysisPanel, AerodynamicExperimentCard
from native_calibration import CalibrationPanel
from native_components import (
    Card,
    DisclosureSection,
    Notice,
    StatusBadge,
    card_layout,
    legend_item,
    line_icon,
    set_dynamic_property,
    text_label,
)
from native_diagnostics import DiagnosticsPanel
from native_reynolds import ReynoldsSetpointWidget
from native_safety import PreRunSafetyDialog
from theme import ThemeMode, Tone

# Page key, navigation icon, navigation title, page title, page subtitle.
PAGES = (
    ("overview", "overview", "Overview", "Tunnel overview", "Live flow conditions, recording and machine status."),
    ("raw", "raw", "Raw Data", "Raw sensor data", "ESP32-S3 / ASPD-4525 telemetry frame and Pitot diagnostics."),
    (
        "cp",
        "analysis",
        "Aerodynamic Analysis",
        "Aerodynamic analysis",
        "Prepare, acquire and analyse pressure experiments.",
    ),
    ("measurements", "measurements", "Measurements", "Measurements", "Recorded Pitot measurements, stored locally."),
    ("storage", "storage", "Storage", "Storage and export", "Local data and USB export of complete runs."),
    ("settings", "settings", "Settings", "Settings", "Acquisition configuration, appearance and calibration."),
)

SETTINGS_ORGANIZATION = "Avans"
SETTINGS_APPLICATION = "WindtunnelHMI"
SETTINGS_THEME_KEY = "appearance/theme"

FLOW_HISTORY_S = 60.0  # Rolling window of the live flow graphs.
PITOT_FRESH_AGE_MS = 150  # Pitot diagnostics older than this are shown as stale.
PITOT_PROGRESS_TIMEOUT_S = 0.3  # Sequence number must advance within this time.
DATA_REFRESH_INTERVAL_S = 3.0  # Measurements/Storage page refresh while visible.
EVENT_LOG_LENGTH = 8
MEASUREMENT_NAME = re.compile(r"[A-Za-z0-9][A-Za-z0-9 _.-]{0,79}")

# Backend status words grouped by tone (system health column).
ALARM_WORDS = {"OFFLINE", "DISCONNECTED", "ERROR", "FAIL", "FAULT"}
WARNING_WORDS = {"UNKNOWN", "UNAVAILABLE", "NO DATA", "NOT COMMISSIONED"}
NORMAL_WORDS = {"OK", "ONLINE", "CONNECTED", "LOCAL"}


def health_tone(value: str) -> Tone:
    word = value.upper()
    if word in ALARM_WORDS:
        return Tone.ALARM
    if word in WARNING_WORDS:
        return Tone.WARNING
    if word in NORMAL_WORDS:
        return Tone.NORMAL
    return Tone.INACTIVE


# Firmware reject reasons that only say "no usable held value"; the latest
# acquisition result (e.g. I2C_NACK) is then the more specific cause.
PITOT_GENERIC_REJECTS = {"NO_MEASUREMENT", "EXPIRED"}


def pitot_reject_reason(diagnostics: dict) -> str | None:
    """Return the firmware's reason the Pitot value is not usable, or None.

    Uses the wire keys pitot_reject_reason and pitot_acquisition_result as
    sent by the ESP32; returns None when no reason is reported.
    """
    reject = diagnostics.get("pitot_reject_reason")
    result = diagnostics.get("pitot_acquisition_result")
    if not reject or reject == "NONE":
        return None
    if reject in PITOT_GENERIC_REJECTS and result and result not in {"OK", "NONE", "CALIBRATING"}:
        return str(result)
    return str(reject)


class OperatorNumericInput(QLineEdit):
    """Plain native text input, independent of QAbstractSpinBox text painting.

    Accepts both decimal comma and decimal point. The numeric range is validated
    before a command may be sent to the backend.
    """

    def __init__(self, maximum, unit, parent=None):
        super().__init__(parent)
        self._maximum = float(maximum)
        self.minimum_value = 0.0
        self.setObjectName("operatorNumericInput")
        self.setAlignment(Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter)
        self.setMaxLength(8)
        self.setValidator(QRegularExpressionValidator(QRegularExpression(r"\d{0,3}(?:[.,]\d{0,2})?"), self))
        self.setMinimumHeight(theme.current().dimensions.control_height_large)
        self.setPlaceholderText(f"0.00 {unit}")
        self.setClearButtonEnabled(True)
        self.setStyleSheet(theme.input_stylesheet(theme.current()))
        self.setValue(0.0)

    def maximum(self):
        return self._maximum

    def setMaximum(self, maximum):
        self._maximum = float(maximum)

    def setValue(self, value):
        numeric = float(value)
        if math.isfinite(numeric):
            self.setText(f"{numeric:.2f}")

    def value(self):
        raw = self.text().strip().replace(",", ".")
        if not raw or raw.endswith("."):
            raise ValueError("Enter a valid number.")
        try:
            value = float(raw)
        except ValueError as exc:
            raise ValueError("Enter a valid number.") from exc
        if not math.isfinite(value) or not self.minimum_value <= value <= self._maximum:
            raise ValueError(f"Enter a number between {self.minimum_value:g} and {self._maximum:g}.")
        return value

    def has_valid_value(self):
        try:
            self.value()
            return True
        except ValueError:
            return False


class ContentPageStack(QStackedWidget):
    """Prevent a tall Settings/Calibration page from resizing every main page.

    QStackedWidget normally bases its minimum size on the largest hidden page.
    The calibration tab contains a scrollable form, so letting that form
    determine the parent minimum can push all other content offscreen.
    """

    def __init__(self, parent=None):
        super().__init__(parent)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)
        self.setMinimumSize(0, 0)
        self.currentChanged.connect(self.updateGeometry)

    def sizeHint(self):
        current = self.currentWidget()
        if current is None:
            return QSize(760, 500)
        hint = current.sizeHint()
        # This stack fills the available central area; individual pages scroll.
        return QSize(min(1000, max(640, hint.width())), min(660, max(420, hint.height())))

    def minimumSizeHint(self):
        # Never inherit the unbounded height of a hidden calibration form.
        return QSize(320, 200)


class FlowChart(QWidget):
    """Rolling line graph of the last 60 s; a None value breaks the line."""

    def __init__(self, series, y_label, parent=None):
        super().__init__(parent)
        self.setMinimumHeight(150)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)
        self.points = []
        self.y_min = 0.0
        self.y_max = 45.0
        # (key, series colour index or "reference", dashed)
        self.series = series
        self.y_label = y_label

    def set_points(self, points, y_max):
        self.points = points
        self.y_max = max(self.y_min + 1.0, float(y_max))
        if self.isVisible():
            self.update()

    def paintEvent(self, _event):
        t = theme.current()
        colors, dimensions, graph = t.colors, t.dimensions, t.graph
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        rect = self.rect().adjusted(
            dimensions.graph_margin_left,
            dimensions.graph_margin_top,
            -dimensions.graph_margin_right,
            -dimensions.graph_margin_bottom,
        )
        if rect.width() <= 0 or rect.height() <= 0:
            return
        font = painter.font()
        font.setPixelSize(t.typography.graph_px)
        painter.setFont(font)
        divisions = graph.grid_divisions
        label_width = dimensions.graph_margin_left - t.spacing.sm
        for step in range(divisions + 1):
            y = rect.top() + rect.height() * step / divisions
            painter.setPen(QPen(QColor(colors.graph_grid), graph.line_width_grid))
            painter.drawLine(int(rect.left()), int(y), int(rect.right()), int(y))
            value = self.y_min + (self.y_max - self.y_min) * (1 - step / divisions)
            painter.setPen(QColor(colors.graph_axis_text))
            painter.drawText(
                0,
                int(y - 8),
                label_width,
                16,
                Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter,
                f"{value:.0f}",
            )
        for step in range(divisions + 1):
            x = rect.left() + rect.width() * step / divisions
            seconds = FLOW_HISTORY_S * (1 - step / divisions)
            painter.drawText(
                int(x - 24),
                self.height() - 22,
                48,
                16,
                Qt.AlignmentFlag.AlignCenter,
                f"-{seconds:.0f} s" if seconds else "now",
            )
        painter.save()
        painter.translate(12, rect.center().y())
        painter.rotate(-90)
        painter.drawText(-80, -8, 160, 16, Qt.AlignmentFlag.AlignCenter, self.y_label)
        painter.restore()
        if not self.points:
            painter.setPen(QColor(colors.text_tertiary))
            painter.drawText(rect, Qt.AlignmentFlag.AlignCenter, "Waiting for valid flow data")
            return
        newest = self.points[-1]["t"]
        span = self.y_max - self.y_min
        painter.save()
        # Clip with room for the pen: a value at y_min (a stationary fan reads
        # ~0 m/s) lies on the baseline and must not be half cut off.
        pen_room = math.ceil(max(graph.line_width_primary, graph.line_width_secondary))
        painter.setClipRect(rect.adjusted(0, -pen_room, pen_room, pen_room))
        for key, color_index, dashed in self.series:
            color = colors.graph_reference if color_index == "reference" else colors.graph_series[color_index]
            pen = QPen(QColor(color), graph.line_width_secondary if dashed else graph.line_width_primary)
            if dashed:
                pen.setStyle(Qt.PenStyle.DashLine)
            pen.setCapStyle(Qt.PenCapStyle.RoundCap)
            pen.setJoinStyle(Qt.PenJoinStyle.RoundJoin)
            painter.setPen(pen)
            run = []
            for item in self.points + [{"t": newest}]:  # Sentinel closes the last run.
                value = item.get(key)
                if value is None:
                    if len(run) == 1:
                        painter.drawPoint(run[0])  # Isolated sample between gaps: a dot, not nothing.
                    run = []
                    continue
                x = rect.left() + rect.width() * max(0.0, min(1.0, 1 - (newest - item["t"]) / FLOW_HISTORY_S))
                y = rect.bottom() - rect.height() * max(0.0, min(1.0, (float(value) - self.y_min) / span))
                current = QPointF(x, y)
                if run:
                    painter.drawLine(run[-1], current)
                run.append(current)
        painter.restore()


class SignalTower(QWidget):
    """Three lamps mirroring the physical ESP32 signal tower (green, yellow, red).

    Indication only, never a safety function. ``lamps`` is None when no fresh
    telemetry is available; all lamps are then drawn in the "unknown" colour.
    """

    LAMP_SPACING_PX = 20

    def __init__(self, parent=None):
        super().__init__(parent)
        self.lamps = None
        size = theme.current().dimensions.lamp_dot_px
        self.setFixedSize(self.LAMP_SPACING_PX * 2 + size + 4, size + 6)
        self.setAccessibleName("Windtunnel signal tower indicator")

    def set_lamps(self, lamps):
        if lamps != self.lamps:
            self.lamps = lamps
            self.update()

    def paintEvent(self, _event):
        t = theme.current()
        colors = t.colors
        radius = t.dimensions.lamp_dot_px / 2
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        painter.setPen(Qt.PenStyle.NoPen)
        for index, color in enumerate((colors.lamp_green, colors.lamp_yellow, colors.lamp_red)):
            if self.lamps is None:
                fill = colors.lamp_unknown
            else:
                fill = color if self.lamps[index] else colors.lamp_off
            painter.setBrush(QColor(fill))
            painter.drawEllipse(QPointF(2 + radius + index * self.LAMP_SPACING_PX, self.height() / 2), radius, radius)


class ControlInputStack(QStackedWidget):
    """Hidden Reynolds fields must not enlarge the airspeed/manual input panel."""

    def __init__(self, parent=None):
        super().__init__(parent)
        self.currentChanged.connect(self.updateGeometry)

    def sizeHint(self):
        return self.currentWidget().sizeHint() if self.currentWidget() else QSize(0, 0)

    def minimumSizeHint(self):
        return self.currentWidget().minimumSizeHint() if self.currentWidget() else QSize(0, 0)


class VerticalResizeHandle(QFrame):
    """Drag grip for a panel inside a vertically scrolling sidebar."""

    MINIMUM_HEIGHT_PX = 140
    MAXIMUM_HEIGHT_PX = 900

    def __init__(self, target, parent=None):
        super().__init__(parent)
        self.target = target
        self._drag_start = None
        self.setObjectName("verticalResizeHandle")
        self.setFixedHeight(theme.current().dimensions.resize_grip_height)
        self.setCursor(Qt.CursorShape.SizeVerCursor)
        self.setToolTip("Drag up or down to resize diagnostics")
        self.setAccessibleName("Resize diagnostics height")

    def mousePressEvent(self, event):
        if event.button() == Qt.MouseButton.LeftButton:
            self._drag_start = (event.globalPosition().y(), self.target.height())
            event.accept()
        else:
            super().mousePressEvent(event)

    def mouseMoveEvent(self, event):
        if self._drag_start is not None and event.buttons() & Qt.MouseButton.LeftButton:
            y, height = self._drag_start
            new_height = round(height + event.globalPosition().y() - y)
            self.target.setFixedHeight(max(self.MINIMUM_HEIGHT_PX, min(self.MAXIMUM_HEIGHT_PX, new_height)))
            event.accept()
        else:
            super().mouseMoveEvent(event)

    def mouseReleaseEvent(self, event):
        self._drag_start = None
        super().mouseReleaseEvent(event)


class InspectorScrollArea(QScrollArea):
    """Vertical scroll area whose content keeps the height its wrapped text needs.

    QScrollArea sizes resizable content from its minimum size, which ignores the
    extra height of word-wrapped labels in a narrow panel. Without this, the
    layout squeezes controls (for example the Apply buttons) instead of scrolling.
    """

    def setWidget(self, widget):
        super().setWidget(widget)
        widget.installEventFilter(self)

    def eventFilter(self, watched, event):
        if watched is self.widget() and event.type() == QEvent.Type.LayoutRequest:
            QTimer.singleShot(0, self._fit_content)
        return False

    def resizeEvent(self, event):
        super().resizeEvent(event)
        self._fit_content()

    def _fit_content(self):
        content = self.widget()
        if content is None or not content.hasHeightForWidth():
            return
        height = content.heightForWidth(self.viewport().width())
        if height > 0 and content.minimumHeight() != height:
            content.setMinimumHeight(height)


class HMIWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        # INI file in the user's configuration folder; tests redirect it with QSettings.setPath.
        self.settings = QSettings(
            QSettings.Format.IniFormat, QSettings.Scope.UserScope, SETTINGS_ORGANIZATION, SETTINGS_APPLICATION
        )
        saved_theme = str(self.settings.value(SETTINGS_THEME_KEY, ThemeMode.LIGHT.value))
        self.theme = theme.set_current(
            ThemeMode(saved_theme) if saved_theme in ThemeMode._value2member_map_ else ThemeMode.LIGHT
        )
        self.setWindowTitle("Avans Windtunnel · HMI")
        self.resize(1600, 950)
        self.setMinimumSize(1120, 700)
        self.api = ApiClient(self)
        self.network = self.api.network
        # Load the same validated config/config.json used by FastAPI before
        # building the native interface, even if no backend is connected.
        configuration_file = Path(__file__).resolve().parent / "config" / "config.json"
        self.config = Config.model_validate_json(configuration_file.read_text(encoding="utf-8")).model_dump()
        self.config_source = "local"
        self.state = {}
        self.page_key = "overview"
        self.poll_busy = False
        self.history = []
        self.last_events = None
        # Pre-run check confirmed for the current READY period (cleared when READY is left).
        self._pre_run_confirmed = False
        # Open pre-run dialog, closed automatically when the machine leaves READY.
        self._pre_run_dialog = None
        self.last_refresh = 0.0
        self.last_sample_timestamp = None
        self.selected_run_id = None
        self._indicator_signature = None
        self._last_status_ok = 0.0
        self._build_ui()
        self.apply_theme(self.theme.mode)
        # Enforce the configured limits from the local JSON before the async API reply.
        self._on_config(self.config, None)
        self.config_source = "local"
        timing = self.theme.timing
        self.indicator_timer = QTimer(self)
        self.indicator_timer.timeout.connect(self._check_status_freshness)
        self.indicator_timer.start(timing.indicator_tick_ms)
        self.timer = QTimer(self)
        self.timer.timeout.connect(self._poll)
        self.timer.start(timing.status_poll_ms)
        self.clock_timer = QTimer(self)
        self.clock_timer.timeout.connect(lambda: self.clock.setText(datetime.now().strftime("%H:%M:%S")))
        self.clock_timer.start(timing.clock_tick_ms)
        self._get("config", self._on_config)
        self._get("status", self._on_status)

    # ------------------------------------------------------------------ layout

    def _build_ui(self):
        root = QWidget()
        self.setCentralWidget(root)
        layout = QHBoxLayout(root)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(0)
        self.main_splitter = QSplitter(Qt.Orientation.Horizontal)
        self.main_splitter.setObjectName("workspaceSplitter")
        self.main_splitter.setChildrenCollapsible(False)
        self.main_splitter.setHandleWidth(self.theme.dimensions.splitter_handle)
        layout.addWidget(self.main_splitter)
        self._build_navigation()
        self._build_center()
        self._build_inspector()
        self.main_splitter.setStretchFactor(0, 0)
        self.main_splitter.setStretchFactor(1, 1)
        self.main_splitter.setStretchFactor(2, 0)
        d = self.theme.dimensions
        self.main_splitter.setSizes([d.navigation_width, 1000, d.inspector_width])
        for index in (1, 2):
            self.main_splitter.handle(index).setToolTip("Drag left or right to resize panels")
        self._show_page("overview")

    def _build_navigation(self):
        s, d = self.theme.spacing, self.theme.dimensions
        self.navigation = QWidget()
        self.navigation.setObjectName("navigation")
        self.navigation.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)
        self.navigation.setMinimumWidth(d.navigation_min_width)
        nav_layout = QVBoxLayout(self.navigation)
        nav_layout.setContentsMargins(s.md, s.xl, s.md, s.lg)
        nav_layout.setSpacing(s.xxs)
        brand = QFrame()
        brand.setObjectName("brandBlock")
        brand.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)
        brand_layout = QVBoxLayout(brand)
        brand_layout.setContentsMargins(s.md, s.md, s.md, s.md)
        brand_layout.setSpacing(s.xs)
        logo = QSvgWidget(str(Path(__file__).resolve().parent / "static" / "avans-wordmark.svg"))
        logo.setFixedSize(104, 40)
        brand_layout.addWidget(logo)
        brand_layout.addWidget(text_label("Windtunnel 2026", "brandTitle"))
        nav_layout.addWidget(brand)
        nav_layout.addSpacing(s.lg)
        nav_layout.addWidget(text_label("Workspace", "navSection"))
        self.nav_buttons = {}
        for key, icon, title, _heading, _description in PAGES:
            button = QPushButton(title)
            button.setObjectName("navButton")
            button.setCheckable(True)
            button.setAccessibleName(title)
            button.setProperty("iconKind", icon)
            button.setIconSize(QSize(d.icon_medium, d.icon_medium))
            button.clicked.connect(lambda checked=False, name=key: self._show_page(name))
            nav_layout.addWidget(button)
            self.nav_buttons[key] = button
        nav_layout.addStretch(1)
        self.exit_button = QPushButton("Exit HMI")
        self.exit_button.setObjectName("exitButton")
        self.exit_button.clicked.connect(self.close)
        nav_layout.addWidget(self.exit_button)
        nav_layout.addSpacing(s.sm)
        nav_layout.addWidget(
            text_label(
                "Supervisory HMI · no safety function. START, STOP and RESET on the machine.",
                "facilityLabel",
                wrap=True,
            )
        )
        self.main_splitter.addWidget(self.navigation)

    def _build_center(self):
        s = self.theme.spacing
        center = QWidget()
        center.setObjectName("center")
        center.setMinimumWidth(420)
        center_layout = QVBoxLayout(center)
        center_layout.setContentsMargins(0, 0, 0, 0)
        center_layout.setSpacing(0)
        toolbar = QWidget()
        toolbar.setObjectName("toolbar")
        toolbar.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)
        toolbar_layout = QHBoxLayout(toolbar)
        toolbar_layout.setContentsMargins(s.xl, 0, s.xl, 0)
        toolbar_layout.setSpacing(s.md)
        # Live data source: ESP32 hardware feed, waiting, or offline.
        self.mode_tag = StatusBadge("WAITING FOR ESP32", Tone.WARNING)
        self.mode_tag.setToolTip("Pitot data source")
        toolbar_layout.addWidget(self.mode_tag, 0, Qt.AlignmentFlag.AlignVCenter)
        toolbar_layout.addStretch(1)
        # Always-visible, non-safety mirror of the physical signal tower.
        self.status_lamp = SignalTower()
        self.status_lamp.setToolTip("ESP32 status UNKNOWN")
        self.status_label = text_label("UNKNOWN", "machineStateLabel")
        self.status_label.setMinimumWidth(96)
        self.status_label.setToolTip("Waiting for fresh ESP32 telemetry")
        self.connection = StatusBadge("CONNECTING", Tone.WARNING)
        self.connection.setToolTip("Connection between this HMI and its local backend")
        self.clock = text_label("--:--:--", "clock")
        toolbar_layout.addWidget(self.status_lamp, 0, Qt.AlignmentFlag.AlignVCenter)
        toolbar_layout.addWidget(self.status_label, 0, Qt.AlignmentFlag.AlignVCenter)
        toolbar_layout.addWidget(self.connection, 0, Qt.AlignmentFlag.AlignVCenter)
        toolbar_layout.addWidget(self.clock, 0, Qt.AlignmentFlag.AlignVCenter)
        center_layout.addWidget(toolbar)

        main = QWidget()
        main.setObjectName("workspace")
        main_layout = QVBoxLayout(main)
        main_layout.setContentsMargins(s.xxl, s.xl, s.xxl, s.md)
        main_layout.setSpacing(s.lg)
        heading = QVBoxLayout()
        heading.setSpacing(s.xxs)
        self.page_title = text_label(PAGES[0][3], "pageTitle")
        self.page_description = text_label(PAGES[0][4], "pageSubtitle")
        heading.addWidget(self.page_title)
        heading.addWidget(self.page_description)
        main_layout.addLayout(heading)
        self.pages = ContentPageStack()
        self._build_overview()
        self._build_raw()
        self._build_cp()
        self._build_measurements()
        self._build_storage()
        self._build_settings()
        main_layout.addWidget(self.pages, 1)
        center_layout.addWidget(main, 1)
        self.main_splitter.addWidget(center)

    def _build_inspector(self):
        s, d = self.theme.spacing, self.theme.dimensions
        self.right = QWidget()
        self.right.setObjectName("inspector")
        self.right.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)
        layout = QVBoxLayout(self.right)
        layout.setContentsMargins(s.lg, s.xl, s.lg, s.lg)
        layout.setSpacing(s.md)
        title_row = QHBoxLayout()
        title_row.addWidget(text_label("Wind tunnel", "inspectorTitle"))
        title_row.addStretch(1)
        self.tunnel_badge = StatusBadge("UNKNOWN", Tone.ALARM)
        title_row.addWidget(self.tunnel_badge, 0, Qt.AlignmentFlag.AlignVCenter)
        layout.addLayout(title_row)
        self.tunnel_state_detail = text_label(
            "ESP32 telemetry unavailable. Fan may still rotate.", "secondaryText", wrap=True
        )
        layout.addWidget(self.tunnel_state_detail)
        self.waiting_for_heading = text_label("Waiting for", "fieldLabel")
        self.waiting_for_text = text_label("Detailed WAIT diagnostics unavailable.", "secondaryText", wrap=True)
        self.waiting_for_heading.setVisible(False)
        self.waiting_for_text.setVisible(False)
        layout.addWidget(self.waiting_for_heading)
        layout.addWidget(self.waiting_for_text)
        readings = QHBoxLayout()
        readings.setSpacing(s.md)
        self.side_speed = self._side_reading(readings, "Live airspeed")
        self.side_stability = self._side_reading(readings, "Flow stability")
        layout.addLayout(readings)
        layout.addWidget(self._build_control_panel())

        self.health_card = Card(role="inset")
        health_layout = card_layout(self.health_card, s.xs + 2)
        health_layout.addWidget(text_label("System health", "sectionTitle"))
        self.health_labels = {}
        for key, label in (
            ("host", "HMI / host"),
            ("connection", "ESP32"),
            ("pitot", "Pitot"),
            ("vfd", "Fan / VFD"),
            ("logger", "Recording"),
            ("storage", "Storage"),
        ):
            row = QHBoxLayout()
            row.addWidget(text_label(label, "secondaryText"))
            row.addStretch(1)
            value = text_label("CHECKING", "statusValue")
            value.setProperty("tone", Tone.WARNING.value)
            value.setAlignment(Qt.AlignmentFlag.AlignRight)
            row.addWidget(value)
            health_layout.addLayout(row)
            self.health_labels[key] = value
        self.usb_status_text = "USB storage · CHECKING"
        layout.addWidget(self.health_card)
        self.warnings = Notice("Waiting for ESP32 Pitot data", Tone.WARNING)
        layout.addWidget(self.warnings)

        self.event_list = QWidget()
        self.event_list.setObjectName("eventList")
        self.event_list_layout = QVBoxLayout(self.event_list)
        self.event_list_layout.setContentsMargins(s.xs, 0, 0, 0)
        self.event_list_layout.setSpacing(0)
        self.event_list_layout.addStretch(1)
        self.event_section = DisclosureSection("Event log", self.event_list, expanded=True)
        layout.addWidget(self.event_section)

        self.diagnostics_text = DiagnosticsPanel()
        self.diagnostics_text.setFixedHeight(270)
        self.diagnostics_section = DisclosureSection("System diagnostics", self.diagnostics_text)
        self.diagnostics_toggle = self.diagnostics_section.toggle
        self.diagnostics_resize = VerticalResizeHandle(self.diagnostics_text)
        self.diagnostics_resize.setVisible(False)
        self.diagnostics_toggle.toggled.connect(self.diagnostics_resize.setVisible)
        layout.addWidget(self.diagnostics_section)
        layout.addWidget(self.diagnostics_resize)

        details = QWidget()
        details_layout = QVBoxLayout(details)
        details_layout.setContentsMargins(s.sm, 0, 0, 0)
        details_layout.setSpacing(s.xs)
        self.vfd_status_text = text_label("VFD: UNKNOWN", "footnote", wrap=True)
        self.timing_status_text = text_label("Control cycle: awaiting telemetry", "footnote", wrap=True)
        details_layout.addWidget(self.vfd_status_text)
        details_layout.addWidget(self.timing_status_text)
        layout.addWidget(DisclosureSection("Drive and timing details", details))
        layout.addStretch(1)

        self.right_scroll = InspectorScrollArea()
        self.right_scroll.setObjectName("inspectorScroll")
        self.right_scroll.setWidgetResizable(True)
        self.right_scroll.setFrameShape(QFrame.Shape.NoFrame)
        self.right_scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        self.right_scroll.setMinimumWidth(d.inspector_min_width)
        self.right_scroll.setWidget(self.right)
        self.main_splitter.addWidget(self.right_scroll)

    def _build_control_panel(self):
        """Mode, setpoint and Reynolds inputs. Selecting a mode never sends a command."""
        s = self.theme.spacing
        control = Card(role="inset")
        control_layout = card_layout(control, s.xs + 2)
        control_layout.addWidget(text_label("Control mode", "fieldLabel"))
        self.mode_select = QComboBox()
        self.mode_select.addItems(["AUTO", "MANUAL", "AUTO — Reynolds number"])
        self.mode_select.setToolTip("AUTO: Pitot airspeed feedback control. MANUAL: V20 frequency command.")
        control_layout.addWidget(self.mode_select)
        self.mode_apply = QPushButton("Apply mode")
        self.mode_apply.setEnabled(False)
        self.mode_apply.setToolTip(
            "AUTO regulates Pitot airspeed; MANUAL commands V20 frequency with a smooth ramp. Changes require READY."
        )
        self.mode_apply.clicked.connect(self._apply_mode)
        control_layout.addWidget(self.mode_apply)
        self.mode_explanation = text_label(
            "AUTO regulates airspeed using the Pitot sensor. MANUAL commands the V20 frequency.", "footnote", wrap=True
        )
        control_layout.addWidget(self.mode_explanation)
        # A locally selected mode is only a draft until the ESP32 confirms it.
        self._mode_draft = False
        self.setpoint_initialized = False
        self.setpoint_spin = OperatorNumericInput(self.config["max_airspeed_ms"], "m/s")
        self.setpoint_spin.setToolTip(
            "Enter a desired airflow velocity in m/s. Applying requires a connected ESP32 in AUTO mode."
        )
        self.setpoint_apply = QPushButton("Apply setpoint")
        self.setpoint_apply.setObjectName("primaryButton")
        self.setpoint_apply.setEnabled(False)
        self.setpoint_apply.clicked.connect(self._apply_setpoint)
        self.setpoint_spin.textChanged.connect(lambda _: self._refresh_mode_controls())
        self.manual_hz = OperatorNumericInput(self.config["max_manual_frequency_hz"], "Hz")
        self.manual_hz.setToolTip("Enter a V20 frequency. Applying requires MANUAL mode.")
        self.manual_apply = QPushButton("Apply frequency")
        self.manual_apply.setObjectName("primaryButton")
        self.manual_apply.setEnabled(False)
        self.manual_apply.clicked.connect(self._apply_hz)
        self.manual_hz.textChanged.connect(lambda _: self._refresh_mode_controls())
        # Only show inputs appropriate to the selected control mode.
        self.mode_value_stack = ControlInputStack()
        for caption, field, button in (
            ("Airspeed setpoint [m/s]", self.setpoint_spin, self.setpoint_apply),
            ("Manual fan frequency [Hz]", self.manual_hz, self.manual_apply),
        ):
            page = QWidget()
            page_layout = QVBoxLayout(page)
            page_layout.setContentsMargins(0, 0, 0, 0)
            page_layout.setSpacing(s.sm)
            page_layout.addWidget(text_label(caption, "fieldLabel"))
            page_layout.addWidget(field)
            page_layout.addWidget(button)
            self.mode_value_stack.addWidget(page)
        self.reynolds_widget = ReynoldsSetpointWidget(self._refresh_mode_controls, self._apply_reynolds)
        self.mode_value_stack.addWidget(self.reynolds_widget)
        self.mode_value_stack.setCurrentIndex(0)
        self.mode_select.currentTextChanged.connect(self._on_mode_selection_changed)
        control_layout.addSpacing(s.xs)
        control_layout.addWidget(self.mode_value_stack)
        self.input_validation = text_label("", "validationMessage", wrap=True)
        control_layout.addWidget(self.input_validation)
        self.control_lock_reason = Notice(
            "Waiting for ESP32 connection. Values can be entered, but commands are locked.", Tone.WARNING
        )
        control_layout.addWidget(self.control_lock_reason)
        return control

    def _side_reading(self, layout, title):
        box = QVBoxLayout()
        box.setSpacing(0)
        box.addWidget(text_label(title, "fieldLabel"))
        value = text_label("—", "valueMedium")
        box.addWidget(value)
        layout.addLayout(box)
        return value

    def _card(self, layout, title=None, subtitle=None):
        card = Card()
        box = card_layout(card)
        if title:
            box.addWidget(text_label(title, "sectionTitle"))
        if subtitle:
            box.addWidget(text_label(subtitle, "footnote", wrap=True))
        layout.addWidget(card)
        return card, box

    def _metric(self, parent_layout, title, unit, key):
        card = Card()
        box = card_layout(card, self.theme.spacing.xs)
        value = text_label("—", "metricValue")
        value_row = QHBoxLayout()
        value_row.setSpacing(self.theme.spacing.xs + 2)
        value_row.addWidget(value, 0, Qt.AlignmentFlag.AlignVCenter)
        if unit:
            unit_label = text_label(unit, "metricUnit")
            value_row.addWidget(unit_label, 0, Qt.AlignmentFlag.AlignBottom)
        value_row.addStretch(1)
        note = text_label("", "footnote")
        box.addWidget(text_label(title, "fieldLabel"))
        box.addLayout(value_row)
        box.addWidget(note)
        parent_layout.addWidget(card)
        setattr(self, key, value)
        setattr(self, f"{key}_note", note)

    def _scroll_page(self, content, name=None):
        page = QScrollArea()
        if name:
            page.setObjectName(name)
        page.setFrameShape(QFrame.Shape.NoFrame)
        page.setWidgetResizable(True)
        page.setWidget(content)
        return page

    def _build_overview(self):
        """Operation screen: live flow, recording and the operating point; nothing else."""
        s = self.theme.spacing
        self.overview_content = QWidget()
        self.overview_content.setObjectName("overviewContent")
        layout = QVBoxLayout(self.overview_content)
        layout.setContentsMargins(0, 0, s.xs, 0)
        layout.setSpacing(s.md)
        self.metrics_widget = QWidget()
        self.metrics_widget.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Fixed)
        metrics = QHBoxLayout(self.metrics_widget)
        metrics.setContentsMargins(0, 0, 0, 0)
        metrics.setSpacing(s.md)
        self._metric(metrics, "Airspeed · measured", "m/s", "airspeed")
        self._metric(metrics, "Dynamic pressure", "Pa", "dynamic")
        self._metric(metrics, "Temperature", "°C", "temperature")
        self._metric(metrics, "Reynolds number", "", "reynolds_metric")
        self.airspeed.setText("0.00")
        self.dynamic.setText("0.0")
        self.dynamic_note.setText("q∞ from Pitot differential pressure")
        self.temperature_note.setText("Test section ambient")
        self.reynolds_metric_note.setText("Enter chord in the control panel")
        layout.addWidget(self.metrics_widget)

        self.chart_card = Card()
        chart_layout = card_layout(self.chart_card, s.xs + 2)
        chart_heading = QHBoxLayout()
        chart_title = QVBoxLayout()
        chart_title.setSpacing(1)
        chart_title.addWidget(text_label("Flow velocity", "sectionTitle"))
        chart_title.addWidget(text_label("Pitot airspeed with 5 s rolling mean · last 60 s", "footnote"))
        chart_heading.addLayout(chart_title)
        chart_heading.addStretch(1)
        self.chart_legend = QHBoxLayout()
        chart_heading.addLayout(self.chart_legend)
        chart_layout.addLayout(chart_heading)
        self.chart = FlowChart((("mean", "reference", True), ("speed", 0, False)), "Airspeed [m/s]")
        chart_layout.addWidget(self.chart, 1)
        # Operating point: one compact line instead of a separate card.
        self.operating_card = QWidget()
        operating = QHBoxLayout(self.operating_card)
        operating.setContentsMargins(0, s.xs, 0, 0)
        operating.setSpacing(s.xl)
        self.operating_values = {}
        for key, title in (
            ("mean", "5 s mean"),
            ("std", "Variation σ"),
            ("range", "5 s min / max"),
            ("stability", "Stability"),
            ("fan", "Fan / VFD"),
        ):
            cell = QVBoxLayout()
            cell.setSpacing(0)
            cell.addWidget(text_label(title, "fieldLabel"))
            value = text_label("—", "valueSmall")
            cell.addWidget(value)
            operating.addLayout(cell)
            self.operating_values[key] = value
        operating.addStretch(1)
        self.stream_note = text_label("Waiting for telemetry", "footnote")
        operating.addWidget(self.stream_note, 0, Qt.AlignmentFlag.AlignBottom)
        self.flow_summary = self.operating_values["mean"]
        self.flow_summary_std = self.operating_values["std"]
        self.flow_summary_range = self.operating_values["range"]
        chart_layout.addWidget(self.operating_card)
        layout.addWidget(self.chart_card, 1)

        self.recording_card = Card()
        recording = card_layout(self.recording_card)
        heading = QHBoxLayout()
        heading.setSpacing(s.md)
        title = QVBoxLayout()
        title.setSpacing(1)
        title.addWidget(text_label("Measurement recording", "sectionTitle"))
        title.addWidget(text_label("Saves every new Pitot sample locally as CSV and JSON", "footnote"))
        heading.addLayout(title)
        heading.addStretch(1)
        self.measurement_badge = StatusBadge("IDLE", Tone.INACTIVE)
        heading.addWidget(self.measurement_badge, 0, Qt.AlignmentFlag.AlignTop)
        recording.addLayout(heading)
        fields = QGridLayout()
        fields.setHorizontalSpacing(s.md)
        fields.setVerticalSpacing(s.xs)
        fields.addWidget(text_label("Measurement name", "fieldLabel"), 0, 0)
        fields.addWidget(text_label("Record rate", "fieldLabel"), 0, 1)
        self.measurement_name = QLineEdit()
        self.measurement_name.setPlaceholderText("e.g. NACA0012_AOA5_Run01")
        self.measurement_name.setMaxLength(80)
        fields.addWidget(self.measurement_name, 1, 0)
        self.recording_rate_spin = QSpinBox()
        self.recording_rate_spin.setRange(1, 100)
        self.recording_rate_spin.setSuffix(" Hz")
        self.recording_rate_spin.setValue(int(self.config["default_recording_rate_hz"]))
        self.recording_rate_spin.setToolTip("How often new Pitot data is saved; the ESP32 supplies about 20 samples/s.")
        fields.addWidget(self.recording_rate_spin, 1, 1)
        self.elapsed = text_label("00:00", "valueSmall")
        self.samples = text_label("0", "valueSmall")
        self.sample_rate = text_label("— Hz", "valueSmall")
        for column, (caption, value) in enumerate(
            (("Elapsed", self.elapsed), ("Samples", self.samples), ("Actual rate", self.sample_rate)), start=2
        ):
            fields.addWidget(text_label(caption, "fieldLabel"), 0, column)
            fields.addWidget(value, 1, column)
        self.record_start = QPushButton("Start measurement")
        self.record_start.setObjectName("primaryButton")
        self.record_start.clicked.connect(self._start_recording)
        self.record_stop = QPushButton("Stop and save")
        self.record_stop.clicked.connect(self._stop_recording)
        fields.addWidget(self.record_start, 1, 5)
        fields.addWidget(self.record_stop, 1, 6)
        fields.setColumnStretch(0, 1)
        recording.addLayout(fields)
        self.file_status = text_label("Connect ESP32-S3 via Ethernet to record.", "footnote")
        recording.addWidget(self.file_status)
        layout.addWidget(self.recording_card)
        self.overview_page = self._scroll_page(self.overview_content, "overviewScroll")
        self.pages.addWidget(self.overview_page)

    def _build_raw(self):
        s = self.theme.spacing
        content = QWidget()
        layout = QVBoxLayout(content)
        layout.setContentsMargins(0, 0, s.xs, 0)
        layout.setSpacing(s.md)
        self.raw_empty = self._empty_state(
            "ESP32",
            "No sensor data",
            "ESP32-S3 not connected",
            "Connect the ESP32-S3 via Ethernet to start live Pitot measurements.",
        )
        layout.addWidget(self.raw_empty, 1)
        self.raw_table = self._table(("Channel", "Value", "Unit", "Host timestamp", "Status"))
        self.raw_card, raw_box = self._card(layout, "Sensor telemetry", "Live ESP32-S3 / ASPD-4525 Pitot telemetry")
        raw_box.addWidget(self.raw_table)
        self.raw_json = QPlainTextEdit()
        self.raw_json.setObjectName("codeText")
        self.raw_json.setReadOnly(True)
        self.raw_json.setMaximumHeight(220)
        raw_box.addWidget(DisclosureSection("Complete incoming frame", self.raw_json))
        self.raw_card.hide()
        _, box = self._card(layout, "Pitot diagnostics", "Pressure [Pa]: raw, corrected and filtered")
        state_row = QHBoxLayout()
        state_row.addWidget(text_label("State", "fieldLabel"))
        self.pitot_state = text_label("NO ESP32 DIAGNOSTICS", "statusValue")
        self.pitot_state.setProperty("tone", Tone.INACTIVE.value)
        state_row.addWidget(self.pitot_state)
        state_row.addStretch(1)
        legend = QHBoxLayout()
        for name, index in (("Raw", 1), ("Corrected", 2), ("Filtered", 0)):
            legend.addWidget(legend_item(name, self.theme.colors.graph_series[index]))
        state_row.addLayout(legend)
        box.addLayout(state_row)
        self.pitot_chart = FlowChart(
            (("raw", 1, False), ("corrected", 2, False), ("filtered", 0, False)), "Pressure [Pa]"
        )
        self.pitot_speed_chart = FlowChart((("speed", 0, False),), "Airspeed [m/s]")
        self.pitot_history = []
        self.pitot_last_seq = None
        self.pitot_last_progress = 0.0
        box.addWidget(self.pitot_chart)
        box.addWidget(self.pitot_speed_chart)
        self.pitot_values = text_label("", "codeText", wrap=True)
        self.pitot_values.setTextInteractionFlags(Qt.TextInteractionFlag.TextSelectableByMouse)
        box.addWidget(DisclosureSection("All Pitot diagnostic fields", self.pitot_values))
        self.pages.addWidget(self._scroll_page(content))

    def _build_cp(self):
        self.aerodynamic_experiment = AerodynamicExperimentCard(self)
        self.aerodynamic_panel = AerodynamicAnalysisPanel(self, self.aerodynamic_experiment)
        self.pages.addWidget(self.aerodynamic_panel)

    def _empty_state(self, icon, title, message, detail, min_height=320):
        s = self.theme.spacing
        frame = QFrame()
        frame.setObjectName("emptyState")
        frame.setMinimumHeight(min_height)
        layout = QVBoxLayout(frame)
        layout.setContentsMargins(s.xxl, s.xxl, s.xxl, s.xxl)
        layout.setSpacing(s.sm)
        layout.addStretch(1)
        icon_label = text_label(icon, "emptyStateIcon")
        icon_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        icon_label.setFixedHeight(44)
        layout.addWidget(icon_label, 0, Qt.AlignmentFlag.AlignHCenter)
        layout.addSpacing(s.sm)
        for text, role in ((title, "emptyStateTitle"), (message, "emptyStateMessage"), (detail, "emptyStateDetail")):
            label = text_label(text, role, wrap=True)
            label.setAlignment(Qt.AlignmentFlag.AlignCenter)
            layout.addWidget(label)
        layout.addStretch(1)
        return frame

    def _table(self, headers):
        table = QTableWidget(0, len(headers))
        table.setHorizontalHeaderLabels(headers)
        table.horizontalHeader().setSectionResizeMode(QHeaderView.ResizeMode.Stretch)
        table.verticalHeader().setVisible(False)
        table.setAlternatingRowColors(True)
        table.setEditTriggers(QTableWidget.EditTrigger.NoEditTriggers)
        table.setSelectionBehavior(QTableWidget.SelectionBehavior.SelectRows)
        return table

    def _build_measurements(self):
        s = self.theme.spacing
        content = QWidget()
        layout = QVBoxLayout(content)
        layout.setContentsMargins(0, 0, s.xs, 0)
        layout.setSpacing(s.md)
        card = Card()
        box = card_layout(card)
        heading = QHBoxLayout()
        heading_text = QVBoxLayout()
        heading_text.setSpacing(1)
        heading_text.addWidget(text_label("Measurement library", "sectionTitle"))
        heading_text.addWidget(text_label("Stored locally · full CSV and JSON preserved per run", "footnote"))
        heading.addLayout(heading_text)
        heading.addStretch(1)
        refresh = QPushButton("Refresh")
        refresh.setObjectName("plainButton")
        refresh.clicked.connect(self._refresh_data)
        heading.addWidget(refresh, 0, Qt.AlignmentFlag.AlignVCenter)
        box.addLayout(heading)
        self.measurements_table = self._table(("Experiment", "Timestamp", "Duration", "Avg. m/s", "Samples", "Export"))
        self.measurements_table.cellClicked.connect(self._select_run)
        self.measurements_table.hide()
        box.addWidget(self.measurements_table)
        self.measurements_empty = self._empty_state(
            "REC",
            "No measurements yet",
            "No recorded datasets are available",
            "Connect the ESP32-S3 and start a measurement from the overview to create your first dataset.",
            min_height=250,
        )
        box.addWidget(self.measurements_empty)
        layout.addWidget(card)

        detail_card = Card()
        detail = card_layout(detail_card, s.md)
        detail_heading = QHBoxLayout()
        self.measurement_detail_title = text_label("Measurement details", "sectionTitle")
        detail_heading.addWidget(self.measurement_detail_title)
        detail_heading.addStretch(1)
        self.measurement_export_badge = StatusBadge("LOCAL COPY", Tone.INACTIVE)
        detail_heading.addWidget(self.measurement_export_badge)
        detail.addLayout(detail_heading)
        self.measurement_summary = {}
        summary = QGridLayout()
        summary.setHorizontalSpacing(s.xl)
        summary.setVerticalSpacing(s.xs)
        for index, (key, title) in enumerate(
            (
                ("average", "Average airspeed"),
                ("duration", "Duration"),
                ("samples", "Samples"),
                ("target_rate", "Target rate"),
                ("actual_rate", "Actual rate"),
            )
        ):
            summary.addWidget(text_label(title, "fieldLabel"), 0, index)
            value = text_label("—", "valueMedium")
            summary.addWidget(value, 1, index)
            self.measurement_summary[key] = value
        detail.addLayout(summary)
        downloads = QHBoxLayout()
        self.download_raw = QPushButton("Download complete raw CSV")
        self.download_processed = QPushButton("Download complete processed CSV")
        self.download_raw.setEnabled(False)
        self.download_processed.setEnabled(False)
        self.download_raw.clicked.connect(lambda: self._download_run_file("raw_data.csv"))
        self.download_processed.clicked.connect(lambda: self._download_run_file("processed_data.csv"))
        downloads.addWidget(self.download_raw)
        downloads.addWidget(self.download_processed)
        downloads.addStretch(1)
        detail.addLayout(downloads)
        detail.addWidget(
            text_label("Previews show the first 200 rows; download the CSV for every recorded sample.", "footnote")
        )
        self.measurement_metadata = QPlainTextEdit()
        self.measurement_metadata.setObjectName("codeText")
        self.measurement_metadata.setReadOnly(True)
        self.measurement_metadata.setMaximumHeight(260)
        self.measurement_raw_preview = self._table(())
        self.measurement_raw_preview.setMaximumHeight(260)
        self.measurement_processed_preview = self._table(())
        self.measurement_processed_preview.setMaximumHeight(260)
        self.measurement_sections = [
            DisclosureSection(title, content)
            for title, content in (
                ("Experiment metadata", self.measurement_metadata),
                ("Raw Pitot data · preview", self.measurement_raw_preview),
                ("Processed flow data · preview", self.measurement_processed_preview),
            )
        ]
        for section in self.measurement_sections:
            detail.addWidget(section)
        self.measurement_detail_card = detail_card
        self.measurement_detail_card.hide()
        layout.addWidget(detail_card)
        layout.addStretch(1)
        self.pages.addWidget(self._scroll_page(content))

    def _build_storage(self):
        s = self.theme.spacing
        page = QWidget()
        layout = QVBoxLayout(page)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(s.md)
        metrics = QHBoxLayout()
        metrics.setSpacing(s.md)
        self._metric(metrics, "Local free space", "", "local_space")
        self._metric(metrics, "USB storage", "", "usb_space")
        self._metric(metrics, "Awaiting export", "", "unexported")
        layout.addLayout(metrics)
        _, box = self._card(
            layout, "Export measurements", "Copy complete experiment folders to USB. Local copies are always retained."
        )
        box.addWidget(text_label("Measurement", "fieldLabel"))
        self.export_select = QComboBox()
        box.addWidget(self.export_select)
        buttons = QHBoxLayout()
        for label, handler, primary in (
            ("Export selected", self._export_selected, True),
            ("Export all", self._export_all, False),
            ("Safe eject", self._eject, False),
            ("Reconnect simulated USB", self._reconnect_usb, False),
        ):
            button = QPushButton(label)
            if primary:
                button.setObjectName("primaryButton")
            button.clicked.connect(handler)
            buttons.addWidget(button)
            setattr(self, f"button_{handler.__name__}", button)
        buttons.addStretch(1)
        box.addLayout(buttons)
        self.export_progress = QProgressBar()
        box.addWidget(self.export_progress)
        self.export_message = text_label("Ready to export", "footnote")
        box.addWidget(self.export_message)
        layout.addStretch(1)
        self.pages.addWidget(page)

    def _build_settings(self):
        s = self.theme.spacing
        page = QWidget()
        layout = QVBoxLayout(page)
        layout.setContentsMargins(0, 0, 0, 0)
        self.settings_tabs = QTabWidget()
        self.settings_tabs.setDocumentMode(True)
        self.settings_tabs.setSizePolicy(QSizePolicy.Policy.Ignored, QSizePolicy.Policy.Expanding)
        self.settings_tabs.setMinimumSize(0, 0)
        general_content = QWidget()
        general_layout = QVBoxLayout(general_content)
        general_layout.setContentsMargins(0, s.md, s.xs, 0)
        general_layout.setSpacing(s.md)

        _, box = self._card(general_layout, "Acquisition", "Live acquisition settings for this HMI.")
        rows = QGridLayout()
        rows.setHorizontalSpacing(s.lg)
        rows.setVerticalSpacing(s.md)
        rows.setColumnStretch(0, 1)
        self.flow_toggle = QCheckBox("Enabled")
        self.flow_toggle.toggled.connect(self._toggle_flow_metrics)
        self._settings_row(
            rows,
            0,
            "5 s flow statistics",
            "Flow stability, rolling mean, standard deviation and min/max.",
            self.flow_toggle,
        )
        self.filter_cutoff = QDoubleSpinBox()
        self.filter_cutoff.setRange(0.1, 10.0)
        self.filter_cutoff.setSingleStep(0.1)
        self.filter_cutoff.setDecimals(1)
        self.filter_cutoff.setSuffix(" Hz")
        self.filter_cutoff.setValue(float(self.config["filter_cutoff_hz"]))
        self.filter_apply = QPushButton("Apply to ESP32")
        self.filter_apply.clicked.connect(self._apply_filter_cutoff)
        self._settings_row(
            rows,
            1,
            "ESP32 pressure low-pass filter",
            "Cutoff frequency, 0.1–10 Hz.",
            self.filter_cutoff,
            self.filter_apply,
        )
        self.graph_max_spin = QDoubleSpinBox()
        self.graph_max_spin.setRange(40.0, 120.0)
        self.graph_max_spin.setSingleStep(5.0)
        self.graph_max_spin.setDecimals(1)
        self.graph_max_spin.setSuffix(" m/s")
        self.graph_max_spin.setValue(float(self.config["graph_max_airspeed_ms"]))
        self.graph_apply = QPushButton("Save graph scale")
        self.graph_apply.clicked.connect(self._apply_graph_airspeed)
        self._settings_row(
            rows,
            2,
            "Graph maximum airspeed",
            "Display scale only; does not change the AUTO setpoint limit.",
            self.graph_max_spin,
            self.graph_apply,
        )
        box.addLayout(rows)
        self.filter_status = text_label("Filter setting will be sent when the ESP32 connects.", "footnote", wrap=True)
        box.addWidget(self.filter_status)
        self.graph_limit_status = text_label(
            "The graph can display airspeeds above the controller limit.", "footnote", wrap=True
        )
        box.addWidget(self.graph_limit_status)

        _, appearance = self._card(general_layout, "Appearance", "Stored for this computer only.")
        appearance_rows = QGridLayout()
        appearance_rows.setColumnStretch(0, 1)
        self.theme_select = QComboBox()
        self.theme_select.addItem("Light", ThemeMode.LIGHT.value)
        self.theme_select.addItem("Dark", ThemeMode.DARK.value)
        self.theme_select.setCurrentIndex(self.theme_select.findData(self.theme.mode.value))
        self.theme_select.currentIndexChanged.connect(
            lambda _: self._select_theme(ThemeMode(self.theme_select.currentData()))
        )
        self._settings_row(
            appearance_rows, 0, "Theme", "Light is recommended for bright laboratory lighting.", self.theme_select
        )
        appearance.addLayout(appearance_rows)

        _, system = self._card(general_layout, "System configuration", "Read from config/config.json via the backend.")
        self.settings_grid = QGridLayout()
        self.settings_grid.setHorizontalSpacing(s.xl)
        self.settings_grid.setVerticalSpacing(s.xs + 2)
        self.settings_grid.setColumnStretch(1, 1)
        system.addLayout(self.settings_grid)
        system.addWidget(
            text_label(
                "Hardware: ESP32-S3 with ASPD-4525 differential pressure sensor over Ethernet TCP. "
                "Multi-point pressure taps and angle-of-attack sensing are not connected yet.",
                "footnote",
                wrap=True,
            )
        )
        general_layout.addStretch(1)
        self.settings_tabs.addTab(self._scroll_page(general_content), "General")
        self.calibration_panel = CalibrationPanel(self)
        self.settings_tabs.addTab(self.calibration_panel, "Calibration")
        self.settings_tabs.currentChanged.connect(self._on_settings_tab_changed)
        layout.addWidget(self.settings_tabs)
        self.pages.addWidget(page)

    @staticmethod
    def _settings_row(grid, row, title, description, *controls):
        text = QVBoxLayout()
        text.setSpacing(1)
        text.addWidget(text_label(title))
        text.addWidget(text_label(description, "footnote", wrap=True))
        grid.addLayout(text, row, 0)
        for column, control in enumerate(controls, start=1):
            grid.addWidget(control, row, column)

    def _on_settings_tab_changed(self, index):
        if index == 1:
            self.calibration_panel.refresh_runs()

    # ------------------------------------------------------------------ theme

    def _select_theme(self, mode):
        self.settings.setValue(SETTINGS_THEME_KEY, mode.value)
        self.apply_theme(mode)

    def apply_theme(self, mode):
        """Apply a theme to the whole window. GUI thread only."""
        self.theme = theme.set_current(mode)
        self.setPalette(theme.palette(self.theme))
        self.setStyleSheet(theme.stylesheet(self.theme))
        self._paint_surfaces()
        accent = self.theme.colors.accent
        for button in self.nav_buttons.values():
            button.setIcon(line_icon(button.property("iconKind"), checked_color=accent))
        self.exit_button.setIcon(line_icon("exit"))
        input_style = theme.input_stylesheet(self.theme)
        for field in self.findChildren(QLineEdit, "operatorNumericInput"):
            field.setStyleSheet(input_style)
        self._rebuild_chart_legend()
        self.diagnostics_text.apply_theme()
        # Style metrics (padding, minimum heights) change size hints of cached layouts.
        for widget in self.findChildren(QStackedWidget):
            widget.updateGeometry()
        for widget in self.findChildren(QWidget):
            if type(widget).paintEvent is not QWidget.paintEvent:
                widget.update()

    def _paint_surfaces(self):
        """Paint scroll viewports and tab pages explicitly.

        Windows dark mode can otherwise supply their viewport background, even
        though the window palette is set.
        """
        surfaces = []
        for scroll in self.findChildren(QScrollArea):
            if scroll is self.right_scroll:
                continue
            surfaces.extend([scroll, scroll.viewport(), scroll.widget()])
        for tabs in self.findChildren(QTabWidget):
            surfaces.extend(tabs.widget(index) for index in range(tabs.count()))
        for surface in surfaces:
            if surface is None:
                continue
            surface.setProperty("workspaceSurface", True)
            surface.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)
            surface.setAutoFillBackground(True)
            theme.surface_palette(surface, self.theme)

    def _rebuild_chart_legend(self):
        while self.chart_legend.count():
            item = self.chart_legend.takeAt(0)
            if item.widget():
                item.widget().hide()
                item.widget().deleteLater()
        colors = self.theme.colors
        self.chart_legend.addWidget(legend_item("Actual", colors.graph_series[0]))
        self.chart_legend.addSpacing(self.theme.spacing.sm)
        self.chart_legend.addWidget(legend_item("5 s mean", colors.graph_reference, dashed=True))

    # ------------------------------------------------------------------ navigation

    def _show_page(self, key):
        keys = [item[0] for item in PAGES]
        index = keys.index(key)
        self.page_key = key
        self.pages.setCurrentIndex(index)
        # Recalculate geometry for the selected page, not the tallest hidden page.
        self.pages.updateGeometry()
        self.page_title.setText(PAGES[index][3])
        self.page_description.setText(PAGES[index][4])
        for name, button in self.nav_buttons.items():
            button.setChecked(name == key)
        if key in ("measurements", "storage"):
            self._refresh_data()
        if key == "cp":
            self.aerodynamic_panel.refresh()
        if key == "raw" and self.state:
            self._render_raw(self.state.get("sample") or {}, bool(self.state.get("sensor_fresh")))
        if key == "settings" and self.settings_tabs.currentIndex() == 1:
            self.calibration_panel.refresh_status()

    # ------------------------------------------------------------------ backend access

    def _request(self, path, body=None, callback=None):
        self.api.request(path, body, callback)

    def _get(self, path, callback):
        self._request(path, callback=callback)

    def _post(self, path, body=None, callback=None):
        self._request(path, body={} if body is None else body, callback=callback)

    # ------------------------------------------------------------------ configuration

    def _on_config(self, data, error):
        if error:
            # Keep local validated settings if backend is not running.
            # Applying still requires fresh ESP32 READY status.
            self.config_source = "local"
            return
        validated = Config.model_validate({**self.config, **data})
        self.config = validated.model_dump()
        data = self.config
        self.config_source = "backend"
        self.filter_cutoff.setValue(data["filter_cutoff_hz"])
        self.flow_toggle.blockSignals(True)
        self.flow_toggle.setChecked(data["flow_metrics_enabled"])
        self.flow_toggle.blockSignals(False)
        names = (
            ("simulation", "Simulation mode"),
            ("sample_rate_hz", "Expected Pitot rate [Hz]"),
            ("air_density", "Air density [kg/m³]"),
            ("max_airspeed_ms", "AUTO setpoint limit [m/s]"),
            ("esp32_host", "ESP32 Ethernet host"),
            ("esp32_port", "ESP32 TCP port"),
            ("data_directory", "Local data directory"),
            ("usb_mount_path", "USB mount path"),
            ("simulate_usb", "Simulated USB export"),
        )
        for index, (key, label) in enumerate(names):
            if self.settings_grid.itemAtPosition(index, 0) is None:
                self.settings_grid.addWidget(text_label(label, "secondaryText"), index, 0)
            existing_value = self.settings_grid.itemAtPosition(index, 1)
            if existing_value is None:
                self.settings_grid.addWidget(text_label(str(data.get(key, ""))), index, 1)
            else:
                existing_value.widget().setText(str(data.get(key, "")))
        self.graph_max_spin.setValue(float(data["graph_max_airspeed_ms"]))
        self.chart.set_points(self.history, data["graph_max_airspeed_ms"])
        self.setpoint_spin.setMaximum(float(data["max_airspeed_ms"]))
        self.manual_hz.setMaximum(float(data["max_manual_frequency_hz"]))
        self.manual_hz.minimum_value = float(data["min_manual_frequency_hz"])
        self.recording_rate_spin.setValue(int(data["default_recording_rate_hz"]))
        if hasattr(self, "calibration_panel"):
            self.calibration_panel.set_defaults(data["calibration_defaults"], data)
        self._refresh_mode_controls()

    # ------------------------------------------------------------------ machine status

    def _set_signal_indicator(self, label, lamps=None, detail=""):
        """Non-safety indication; based solely on fresh status telemetry."""
        signature = (label, lamps, detail)
        if signature == self._indicator_signature:
            return
        self._indicator_signature = signature
        self.status_label.setText(label)
        self.status_label.setToolTip(detail)
        self.status_lamp.setToolTip(detail)
        self.status_lamp.set_lamps(lamps)

    def _check_status_freshness(self):
        """Mark the indicator UNKNOWN when the status feed stops; no hardware outputs."""
        if self._last_status_ok and time.monotonic() - self._last_status_ok > self.theme.timing.status_stale_s:
            self._last_status_ok = 0.0
            self._pre_run_confirmed = False
            self.reynolds_widget.unavailable("HMI status feed stale; fresh temperature telemetry required.")
            self._set_signal_indicator("UNKNOWN", None, "HMI status feed stale; fan may still rotate")

    def _update_signal_from_status(self, drive, is_sim, stale, state, fault, pressed):
        if is_sim:
            self._set_signal_indicator("SIMULATION", None, "Simulated data; hardware status is not verified")
            return
        if stale:
            self._set_signal_indicator("UNKNOWN", None, "ESP32 disconnected/stale; fan may still rotate")
            return
        indication = status_indication(drive)
        if not indication["available"]:
            self._set_signal_indicator("UNKNOWN", None, indication["text"])
            return
        # Retain existing operator labels; all three lamp states come from the ESP32.
        if pressed:
            label = "E-STOP"
        elif fault == "EMERGENCY_STOP":
            label = "RESET REQUIRED"
        elif state == "FAULT" or fault not in ("NONE", None):
            label = "FAULT"
        elif drive.get("reset_required") in (1, True) and state != "INIT":
            label = "RESET REQUIRED"
        else:
            label = state
        lamps = (bool(indication["green"]), bool(indication["yellow"]), bool(indication["red"]))
        self._set_signal_indicator(label, lamps, indication["text"])

    def _selected_mode(self):
        # Reynolds is an HMI input representation, never an ESP32 mode.
        return "MANUAL" if self.mode_select.currentText() == "MANUAL" else "AUTO"

    def _on_mode_selection_changed(self, _selected):
        # Update the visible input immediately, even when no ESP32 is connected.
        self._mode_draft = True
        self.mode_value_stack.setCurrentIndex(self.mode_select.currentIndex())
        self._refresh_mode_controls()

    def _status_feed_fresh(self):
        return (
            bool(self._last_status_ok) and time.monotonic() - self._last_status_ok <= self.theme.timing.status_stale_s
        )

    def _refresh_mode_controls(self):
        drive = self.state.get("esp32") or {}
        online = (
            not self.state.get("simulation", False)
            and not drive.get("stale", True)
            and bool(drive.get("connected", False))
        )
        ready = online and drive.get("state") == "READY"
        selected = self._selected_mode()
        active_mode = drive.get("mode")
        reynolds_selected = self.mode_select.currentIndex() == 2
        self.mode_value_stack.setCurrentIndex(self.mode_select.currentIndex())
        self.mode_apply.setEnabled(online and can_select_mode(drive, selected))
        # Applying an operating point requires physical READY.
        self.setpoint_apply.setEnabled(
            ready
            and selected == active_mode == "AUTO"
            and not reynolds_selected
            and self.setpoint_spin.has_valid_value()
        )
        self.manual_apply.setEnabled(ready and selected == active_mode == "MANUAL" and self.manual_hz.has_valid_value())
        self.reynolds_widget.refresh(self.state, self.config["max_airspeed_ms"])
        if not self._status_feed_fresh():
            self.reynolds_widget.unavailable("HMI status feed unavailable; fresh temperature telemetry required.")
        self.reynolds_widget.apply_button.setEnabled(
            ready
            and selected == active_mode == "AUTO"
            and reynolds_selected
            and self.reynolds_widget.preview is not None
            and not (self.state.get("calibration") or {}).get("active", False)
        )
        actual_reynolds = self.reynolds_widget.values["actual"].text()
        self.reynolds_metric.setText(actual_reynolds)
        self.reynolds_metric_note.setText(
            f"Chord {self.reynolds_widget.chord.text()} mm"
            if actual_reynolds != "—"
            else "Enter chord in the control panel"
        )
        active_input = self.setpoint_spin if selected == "AUTO" else self.manual_hz
        if reynolds_selected or active_input.has_valid_value():
            self.input_validation.setText("")
        else:
            unit = "m/s" if selected == "AUTO" else "Hz"
            self.input_validation.setText(
                f"Invalid value. Enter {active_input.minimum_value:g}–{active_input.maximum():g} {unit}."
            )
        self.input_validation.setVisible(bool(self.input_validation.text()))
        if not online:
            reason, tone = (
                "OFFLINE · Values can be entered, but applying requires a connected ESP32 in READY.",
                Tone.WARNING,
            )
        elif not ready and can_select_mode(drive, selected):
            reason, tone = (
                "Pitot unavailable. Apply MANUAL mode to continue the physical start procedure.",
                Tone.WARNING,
            )
        elif not ready:
            reason, tone = "LOCKED · Apply is only permitted when the physical machine is in READY.", Tone.WARNING
        elif selected != active_mode:
            reason, tone = (
                f"Selected {selected}; ESP32 is still in {active_mode}. Click Apply mode first.",
                Tone.WARNING,
            )
        elif reynolds_selected:
            reason, tone = "AUTO active · Review calculated airspeed, then Apply Reynolds Setpoint.", Tone.INACTIVE
        elif selected == "AUTO":
            reason, tone = "AUTO active · Enter airspeed in m/s, then Apply setpoint.", Tone.INACTIVE
        else:
            reason, tone = "MANUAL active · Enter V20 frequency in Hz, then Apply frequency.", Tone.INACTIVE
        self.control_lock_reason.set_message(reason, tone)

    def _apply_setpoint(self):
        drive = self.state.get("esp32") or {}
        if drive.get("state") != "READY":
            self._show_error("Apply setpoint requires physical READY.")
            return
        if self.mode_select.currentText() != "AUTO" or drive.get("mode") != "AUTO":
            self._show_error("Apply AUTO mode before entering an airspeed setpoint.")
            return
        if self.state.get("simulation") or drive.get("stale", True):
            self._show_error("ESP32 telemetry is not available.")
            return
        try:
            target = self.setpoint_spin.value()
        except ValueError as exc:
            self._show_error(str(exc))
            return
        if not self._confirm_pre_run_safety(f"AUTO · airspeed setpoint {target:.1f} m/s"):
            return
        self.setpoint_apply.setEnabled(False)
        self._post("tunnel/setpoint", {"airspeed_ms": target}, self._command_result("ESP32 setpoint rejected"))

    def _apply_reynolds(self):
        self._refresh_mode_controls()
        if not self.reynolds_widget.apply_button.isEnabled():
            self._show_error(self.reynolds_widget.error or "Reynolds Apply requires fresh AUTO/READY telemetry.")
            return
        payload = dict(self.reynolds_widget.preview)
        summary = f"AUTO · Re {payload['requested_reynolds']:,.0f} → airspeed {payload['airspeed_ms']:.1f} m/s"
        if not self._confirm_pre_run_safety(summary):
            return
        self.reynolds_widget.apply_button.setEnabled(False)
        self._post("tunnel/setpoint", payload, self._command_result())

    def _apply_mode(self):
        if not self.mode_apply.isEnabled():
            self._show_error("Mode selection unavailable in the current state")
            return
        self._post("tunnel/mode", {"mode": self._selected_mode()}, self._command_result())

    def _apply_hz(self):
        drive = self.state.get("esp32") or {}
        if drive.get("state") != "READY":
            self._show_error("Apply frequency requires physical READY.")
            return
        if self.mode_select.currentText() != "MANUAL" or drive.get("mode") != "MANUAL":
            self._show_error("Apply MANUAL mode before entering a frequency.")
            return
        try:
            frequency = self.manual_hz.value()
        except ValueError as exc:
            self._show_error(str(exc))
            return
        if not self._confirm_pre_run_safety(f"MANUAL · V20 frequency {frequency:.1f} Hz"):
            return
        self._post("tunnel/frequency", {"hz": frequency}, self._command_result())

    def _confirm_pre_run_safety(self, request_summary):
        """Ask the operator to confirm the pre-run check once per READY period.

        Operator check only; the ESP32 and the physical safety chain still decide
        whether the fan may run. Returns True when the request may be sent.
        """
        if self._pre_run_confirmed:
            return True
        dialog = PreRunSafetyDialog(request_summary, self)
        self._pre_run_dialog = dialog
        try:
            confirmed = dialog.exec() == QDialog.DialogCode.Accepted
        finally:
            self._pre_run_dialog = None
            dialog.deleteLater()
        # Status polling continues while the dialog is open: re-check READY before sending.
        if confirmed and not self._machine_ready_for_apply():
            self._show_error("The machine left READY while the pre-run check was open; nothing was sent.")
            confirmed = False
        self._pre_run_confirmed = confirmed
        return confirmed

    def _machine_ready_for_apply(self):
        """True when fresh hardware telemetry reports READY; used after the modal dialog."""
        drive = self.state.get("esp32") or {}
        return (
            not self.state.get("simulation", False) and not drive.get("stale", True) and drive.get("state") == "READY"
        )

    def _command_result(self, prefix=None):
        """Callback for tunnel commands: report rejection, otherwise render the returned status."""

        def done(data, error):
            if error:
                self._show_error(f"{prefix}: {error}" if prefix else str(error))
                return
            self._on_status(data, None)

        return done

    def _apply_graph_airspeed(self):
        maximum = self.graph_max_spin.value()
        self.graph_apply.setEnabled(False)

        def done(data, error):
            self.graph_apply.setEnabled(True)
            if error:
                if str(error).strip().lower() == "not found":
                    message = (
                        "The running HMI backend does not support this setting. "
                        "It is probably an older backend still listening on port 8000. "
                        "Stop that backend and restart the current version before saving."
                    )
                else:
                    message = f"Graph scale could not be saved: {error}"
                self._show_error(message)
                self.graph_limit_status.setText("Save failed. Check that the current backend version is running.")
                return
            new_maximum = float(data["graph_max_airspeed_ms"])
            self.config["graph_max_airspeed_ms"] = new_maximum
            self.chart.set_points(self.history, new_maximum)
            self.graph_limit_status.setText(
                f"Graph maximum saved: {new_maximum:g} m/s. AUTO motor setpoint limit remains unchanged."
            )

        self._post("settings/graph-airspeed", {"graph_max_airspeed_ms": maximum}, done)

    def _apply_filter_cutoff(self):
        cutoff_hz = self.filter_cutoff.value()

        def done(data, error):
            self.filter_apply.setEnabled(True)
            if error:
                self._show_error(f"Could not apply ESP32 filter setting: {error}")
                return
            self.config["filter_cutoff_hz"] = data["cutoff_hz"]
            if data["device_confirmed"]:
                self.filter_status.setText(f"ESP32 confirmed a {data['cutoff_hz']:.1f} Hz filter.")
            elif data["command_sent"]:
                self.filter_status.setText("Command sent; waiting for ESP32 telemetry confirmation.")
            else:
                self.filter_status.setText("Setting saved; it will be sent when the ESP32 connects.")

        self.filter_apply.setEnabled(False)
        self._post("settings/pressure-filter", {"cutoff_hz": cutoff_hz}, done)

    def _poll(self):
        if self.poll_busy:
            return
        self.poll_busy = True

        def done(data, error):
            self.poll_busy = False
            if error:
                self._last_status_ok = 0.0
                self.reynolds_widget.unavailable("HMI status feed unavailable; fresh temperature telemetry required.")
                self._set_signal_indicator("UNKNOWN", None, "HMI backend unreachable; fan may still rotate")
                self.connection.set_status("RECONNECTING", Tone.ALARM)
                return
            self.connection.set_status("HMI ONLINE", Tone.NORMAL)
            self._on_status(data, None)

        self._get("status", done)

    def _on_status(self, data, error):
        if error:
            self._last_status_ok = 0.0
            self._pre_run_confirmed = False
            self.reynolds_widget.unavailable("HMI status feed stale; fresh temperature telemetry required.")
            self._set_signal_indicator("UNKNOWN", None, "HMI status request failed; fan may still rotate")
            return
        self._last_status_ok = time.monotonic()
        self.state = data
        if self.page_key == "settings":
            self._render_settings_status(data)
        drive = data.get("esp32") or {}
        is_sim = bool(data.get("simulation"))
        stale = bool(drive.get("stale", True)) if not is_sim else False
        machine_state = data.get("tunnel_state", "UNKNOWN") if is_sim else drive.get("state", "UNKNOWN")
        machine_fault = "NONE" if is_sim else drive.get("fault", "UNKNOWN")
        estop_pressed = drive.get("estop_pressed") == 1
        if is_sim or stale or machine_state != "READY":
            self._pre_run_confirmed = False
            if self._pre_run_dialog is not None:
                # The request was prepared for READY; never send it in another state.
                self._pre_run_dialog.reject()
        waiting_for, _ = wait_diagnostics(drive)
        waiting = not stale and not is_sim and machine_state in {"INIT", "WAIT"}
        self.waiting_for_heading.setVisible(waiting)
        self.waiting_for_text.setVisible(waiting)
        self.waiting_for_text.setText(
            "\n".join(f"- {reason}" for reason in waiting_for) if waiting_for else "No blocking conditions reported."
        )
        self.diagnostics_text.update_status(drive, stale=stale, simulation=is_sim, system=data.get("system"))
        self._update_signal_from_status(drive, is_sim, stale, machine_state, machine_fault, estop_pressed)
        self._render_machine_state(stale, machine_state, machine_fault, estop_pressed)
        online = not stale and not is_sim
        actual_mode = drive.get("mode")
        if online and actual_mode in ("AUTO", "MANUAL"):
            if self._mode_draft and self._selected_mode() == actual_mode:
                self._mode_draft = False
            if not self._mode_draft and self._selected_mode() != actual_mode:
                self.mode_select.blockSignals(True)
                self.mode_select.setCurrentText(actual_mode)
                self.mode_select.blockSignals(False)
        self._refresh_mode_controls()
        if online and not self.setpoint_initialized:
            try:
                self.setpoint_spin.setValue(float(drive.get("sp", 0)))
                self.setpoint_initialized = True
            except (ValueError, TypeError):
                pass
        if stale:
            self.setpoint_initialized = False
        self._render_drive_details(drive, stale)
        self._render_pitot(data)
        live = bool(data.get("sensor_fresh"))
        self._render_flow(data, drive, live, online)
        self._render_recording(data.get("measurement") or {}, live)
        self._render_health(data)
        self._render_events(data.get("events", [])[:EVENT_LOG_LENGTH])
        if self.page_key == "raw":
            self._render_raw(data.get("sample") or {}, live)
        if time.monotonic() - self.last_refresh > DATA_REFRESH_INTERVAL_S and self.page_key in (
            "measurements",
            "storage",
        ):
            self.last_refresh = time.monotonic()
            self._refresh_data()

    def _render_settings_status(self, data):
        if self.settings_tabs.currentIndex() == 1:
            self.calibration_panel.render(data.get("calibration") or {})
        filter_status = data.get("pressure_filter", {})
        configured = filter_status.get("configured_cutoff_hz", self.config["filter_cutoff_hz"])
        reported = filter_status.get("reported_cutoff_hz")
        if filter_status.get("confirmed"):
            self.filter_status.setText(f"ESP32 confirmed a {configured:.1f} Hz filter.")
        elif data.get("hardware_mode") and reported is not None:
            self.filter_status.setText(
                f"Waiting for ESP32 to apply {configured:.1f} Hz; it currently reports {reported:.1f} Hz."
            )
        elif data.get("hardware_mode"):
            self.filter_status.setText("Waiting for firmware telemetry to confirm the filter setting.")
        else:
            self.filter_status.setText("Simulation mode · the filter is sent when ESP32 hardware is connected.")

    def _render_machine_state(self, stale, machine_state, machine_fault, estop_pressed):
        if stale:
            self.tunnel_badge.set_status("UNKNOWN", Tone.ALARM)
            self.tunnel_state_detail.setText("ESP32 status UNKNOWN. Fan may still rotate.")
        elif machine_fault == "EMERGENCY_STOP":
            self.tunnel_badge.set_status("E-STOP", Tone.ALARM)
            self.tunnel_state_detail.setText(
                "E-stop PRESSED; fan may coast."
                if estop_pressed
                else "E-stop released; physical RESET required. Fan may still rotate."
            )
        elif machine_state == "FAULT" or machine_fault not in ("NONE", None):
            self.tunnel_badge.set_status("FAULT", Tone.ALARM)
            self.tunnel_state_detail.setText(f"Fault: {machine_fault}. Physical RESET required.")
        else:
            tone = Tone.NORMAL if machine_state in ("READY", "RUNNING") else Tone.WARNING
            self.tunnel_badge.set_status(machine_state, tone)
            self.tunnel_state_detail.setText(f"State: {machine_state} · physical START, STOP and RESET only")

    def _render_drive_details(self, drive, stale):
        if stale:
            self.vfd_status_text.setText("VFD: no current status")
            self.timing_status_text.setText("Control cycle: awaiting telemetry")
            return
        fixed = self._fixed
        self.vfd_status_text.setText(
            f"Mode {drive.get('mode', 'UNKNOWN')} · Requested {fixed(drive.get('manual_hz'), 2)} Hz"
            f" · Ramped {fixed(drive.get('applied_hz'), 2)} Hz"
            f" · Actual VFD {fixed(drive.get('actual_hz') if drive.get('motor_ok') else None, 2)} Hz"
            f" · Pitot {fixed(drive.get('pv') if drive.get('sensor_ok') else None, 2)} m/s"
            f" · AUTO target {fixed(drive.get('sp'), 2)} m/s"
            f" · Relay {drive.get('safety_relay_ok', 'UNKNOWN')}"
            f" · Reset required {drive.get('reset_required', 'UNKNOWN')}"
            f" · Pi/ESP32 {drive.get('pi_connected', 'UNKNOWN')}"
            f" · motor_ok={int(bool(drive.get('motor_ok')))}"
            f" · sensor_ok={int(bool(drive.get('sensor_ok')))}"
        )
        self.timing_status_text.setText(
            f"Control: {fixed(drive.get('control_hz'), 1)} Hz"
            f" · execution {drive.get('execution_us', '—')} µs"
            f" · overruns {drive.get('overruns', '—')}"
            f" · missed {drive.get('missed_deadlines', '—')}"
        )

    def _render_flow(self, data, drive, live, online):
        sample = data.get("sample") or {}
        connection_status = (data.get("system") or {}).get("connection")
        if live:
            self.mode_tag.set_status("LIVE HARDWARE", Tone.NORMAL)
        elif connection_status == "OFFLINE":
            self.mode_tag.set_status("ESP32 OFFLINE", Tone.ALARM)
        elif online:
            # ESP32 STATUS is fresh; only the Pitot sample feed is missing.
            self.mode_tag.set_status("NO PITOT DATA", Tone.WARNING)
        else:
            self.mode_tag.set_status("WAITING FOR ESP32", Tone.WARNING)
        enabled = self.config["flow_metrics_enabled"]
        stability = sample.get("flow_stability_pct") if enabled else None
        speed = sample.get("airspeed_ms")
        sample_timestamp = sample.get("host_timestamp")
        if sample_timestamp:
            self.airspeed.setText(self._fixed(speed, 2))
            self.dynamic.setText(self._fixed(sample.get("dynamic_pressure_pa"), 1))
            self.temperature.setText(self._fixed(sample.get("temperature_c"), 1))
        # Last values stay visible but dimmed when the feed is not fresh.
        for label in (self.airspeed, self.dynamic, self.temperature, self.reynolds_metric, self.side_speed):
            set_dynamic_property(label, "stale", not live)
        reject = pitot_reject_reason(data.get("pitot_diagnostics") or {})
        if not live and online and not drive.get("sensor_ok") and reject:
            # Feed is up but the ESP32 rejects the Pitot value: say why.
            self.airspeed_note.setText(f"Pitot invalid · {reject}")
        elif not live:
            self.airspeed_note.setText("STALE · last received value" if sample_timestamp else "No Pitot data")
        elif online and drive.get("mode") == "MANUAL":
            self.airspeed_note.setText(f"Manual {self._fixed(drive.get('manual_hz'), 1)} Hz · no airspeed setpoint")
        elif online:
            self.airspeed_note.setText(f"Setpoint {self._fixed(drive.get('sp'), 2)} m/s · AUTO")
        else:
            self.airspeed_note.setText("Pitot-derived velocity")
        fan_hz = drive.get("actual_hz") if online and drive.get("motor_ok") else None
        self.operating_values["fan"].setText(f"{self._fixed(fan_hz, 1)} Hz")
        self.operating_values["stability"].setText(f"{self._fixed(stability, 1)} %" if enabled else "OFF")
        if speed is not None and sample_timestamp != self.last_sample_timestamp:
            self.last_sample_timestamp = sample_timestamp
            now = time.monotonic()
            self.history.append({"t": now, "speed": speed, "mean": sample.get("flow_mean_ms")})
            while self.history and now - self.history[0]["t"] > FLOW_HISTORY_S:
                self.history.pop(0)
            self.chart.set_points(self.history, self.config["graph_max_airspeed_ms"])
            self.side_speed.setText(f"{self._fixed(speed)} m/s")
            self.side_stability.setText(f"{self._fixed(stability, 1)} %" if enabled else "OFF")
            self.flow_summary.setText(f"{self._fixed(sample.get('flow_mean_ms'))} m/s")
            self.flow_summary_std.setText(f"{self._fixed(sample.get('flow_std_ms'), 3)} m/s")
            self.flow_summary_range.setText(
                f"{self._fixed(sample.get('flow_min_ms'))} / {self._fixed(sample.get('flow_max_ms'))} m/s"
            )
        self.stream_note.setText(
            f"Live sensor · sample age {self._fixed(data.get('sample_age_s'), 1)} s"
            if live
            else "Waiting for telemetry"
        )

    def _render_recording(self, measurement, live):
        state = measurement.get("state", "IDLE")
        recording = state == "RECORDING"
        self.measurement_badge.set_status(state, Tone.WARNING if recording else Tone.INACTIVE)
        self.elapsed.setText(self._duration(measurement.get("elapsed_s", 0)))
        self.samples.setText(f"{measurement.get('samples', 0):,}")
        requested_rate = measurement.get("recording_rate_hz")
        actual_rate = measurement.get("actual_sample_rate_hz", 0.0)
        self.sample_rate.setText(
            f"{actual_rate:.1f} Hz"
            if actual_rate
            else f"Target {requested_rate or self.recording_rate_spin.value()} Hz"
        )
        self.recording_rate_spin.setEnabled(not recording)
        if recording:
            self.measurement_name.setText(measurement.get("name", ""))
        self.measurement_name.setEnabled(not recording)
        valid_name = bool(MEASUREMENT_NAME.fullmatch(self.measurement_name.text().strip()))
        self.record_start.setEnabled(live and not recording and valid_name)
        self.record_stop.setEnabled(recording)
        if measurement.get("error"):
            status = measurement["error"]
        elif measurement.get("name"):
            status = f"{measurement.get('file_status')} · {measurement.get('name')}"
        else:
            status = "Ready · enter a measurement name" if live else "Connect ESP32-S3 via Ethernet to record."
        self.file_status.setText(status)

    def _render_health(self, data):
        system = data.get("system") or {}
        for key, label in self.health_labels.items():
            value = str(system.get(key, "—"))
            if label.text() != value:
                label.setText(value)
            label.setToolTip(self.usb_status_text if key == "storage" else value)
            set_dynamic_property(label, "tone", health_tone(value).value)
        errors = data.get("errors", [])
        warnings = data.get("warnings", [])
        if errors:
            tone = Tone.ALARM
        elif warnings:
            tone = Tone.WARNING
        else:
            tone = Tone.INACTIVE
        self.warnings.set_message(" · ".join(errors + warnings) or "No warnings", tone)

    def _render_events(self, events):
        signature = json.dumps(events, sort_keys=True)
        if signature == self.last_events:
            return
        self.last_events = signature
        while self.event_list_layout.count():
            item = self.event_list_layout.takeAt(0)
            if item.widget():
                item.widget().hide()
                item.widget().deleteLater()
        s = self.theme.spacing
        for event in events:
            entry = QFrame()
            entry.setObjectName("eventEntry")
            entry_layout = QVBoxLayout(entry)
            entry_layout.setContentsMargins(s.sm + 1, 0, 0, s.sm)
            entry_layout.setSpacing(s.xxs)
            entry_layout.addWidget(text_label(self._time(event.get("timestamp")), "eventTime"))
            entry_layout.addWidget(text_label(event.get("message", ""), "eventMessage", wrap=True))
            self.event_list_layout.addWidget(entry)
        if not events:
            self.event_list_layout.addWidget(text_label("No events", "eventMessage"))
        self.event_list_layout.addStretch(1)
        self.event_section.set_title(f"Event log ({len(events)})" if events else "Event log")

    def _render_pitot(self, data):
        diagnostics = data.get("pitot_diagnostics") or {}
        now = time.monotonic()
        sequence = diagnostics.get("pitot_sample_seq")
        new = sequence is not None and sequence != self.pitot_last_seq
        if new:
            self.pitot_last_seq = sequence
            self.pitot_last_progress = now
        # Transport freshness: STATUS frames arrive and the acquisition counter
        # (one step per attempt) advances.
        fresh = bool(
            diagnostics
            and data.get("pitot_transport_fresh")
            and now - self.pitot_last_progress < PITOT_PROGRESS_TIMEOUT_S
        )
        # Displayed validity follows the firmware's accepted (held) measurement,
        # not the latest read attempt: one busy/NACK read keeps the last good
        # value until it expires, exactly like the controller's health rule.
        held_valid = diagnostics.get("pitot_valid") == 1 and (
            diagnostics.get("pitot_age_ms", math.inf) < PITOT_FRESH_AGE_MS
        )
        reject = pitot_reject_reason(diagnostics)
        calibrating = not diagnostics.get("pitot_calibrated")
        valid = fresh and (held_valid or (calibrating and diagnostics.get("pitot_read_ok") == 1))
        if not diagnostics:
            state = "NO ESP32 DIAGNOSTICS"
        elif not fresh:
            state = "STALE"
        elif calibrating:
            state = "CALIBRATING"
        elif held_valid:
            state = "LIVE"
        else:
            state = f"INVALID · {reject}" if reject else "INVALID"
        if new and valid:
            values = [
                diagnostics.get(key)
                for key in (
                    "pitot_raw_pressure_pa",
                    "pitot_corrected_pressure_pa",
                    "pitot_filtered_pressure_pa",
                    "pitot_airspeed_ms",
                )
            ]
            if all(isinstance(value, (int, float)) and math.isfinite(value) for value in values):
                if self.pitot_history and now - self.pitot_history[-1]["t"] > PITOT_PROGRESS_TIMEOUT_S:
                    self.pitot_history.append({"t": now - 0.001})  # Gap marker: breaks the plotted line.
                self.pitot_history.append(
                    dict(
                        t=now,
                        raw=values[0],
                        corrected=values[1],
                        filtered=values[2],
                        speed=values[3] if diagnostics.get("pitot_valid") else None,
                    )
                )
        while self.pitot_history and now - self.pitot_history[0]["t"] > FLOW_HISTORY_S:
            self.pitot_history.pop(0)
        self.pitot_state.setText(state)
        set_dynamic_property(self.pitot_state, "tone", (Tone.NORMAL if state == "LIVE" else Tone.ALARM).value)
        self.pitot_values.setText("\n".join(f"{key}: {value}" for key, value in sorted(diagnostics.items())))
        pressures = [p[k] for p in self.pitot_history for k in ("raw", "corrected", "filtered") if k in p]
        self.pitot_chart.y_min = min([0.0] + pressures) - 1
        self.pitot_chart.set_points(self.pitot_history, max([1.0] + pressures) + 1)
        self.pitot_speed_chart.set_points(self.pitot_history, self.config["graph_max_airspeed_ms"])

    def _render_raw(self, sample, live):
        self.raw_empty.setVisible(not live)
        self.raw_card.setVisible(live)
        if not live:
            return
        rows = (
            ("Pitot differential pressure", sample.get("differential_pressure_pa"), "Pa", "MEASURED"),
            ("Dynamic pressure", sample.get("dynamic_pressure_pa"), "Pa", "DERIVED"),
            ("Airspeed", sample.get("airspeed_ms"), "m/s", "DERIVED"),
            ("Airspeed", sample.get("airspeed_kmh"), "km/h", "DERIVED"),
            ("Sensor temperature", sample.get("temperature_c"), "°C", "MEASURED"),
            ("Flow stability", sample.get("flow_stability_pct"), "%", "5 S WINDOW"),
            ("Fan / VFD output", sample.get("fan_output_pct"), "%", "ESP32"),
        )
        timestamp = self._time(sample.get("host_timestamp"))
        self.raw_table.setRowCount(len(rows))
        for row_index, (name, value, unit, state) in enumerate(rows):
            for column, text in enumerate((name, self._fixed(value, 4), unit, timestamp, state)):
                self.raw_table.setItem(row_index, column, QTableWidgetItem(str(text)))
        if self.raw_json.isVisible():
            self.raw_json.setPlainText(json.dumps(sample, indent=2, ensure_ascii=False))

    # ------------------------------------------------------------------ measurements and storage

    def _refresh_data(self):
        self._get("measurements", self._on_runs)
        self._get("storage", self._on_storage)

    def _on_runs(self, runs, error):
        if error:
            self._show_error(error)
            return
        selected_run_id = self.selected_run_id
        self.measurements_table.setRowCount(len(runs))
        self.measurements_empty.setVisible(not runs)
        self.measurements_table.setVisible(bool(runs))
        for row, run in enumerate(runs):
            values = (
                f"{run.get('name', '')} · {run.get('state', '')}",
                self._time(run.get("timestamp")),
                self._duration(run.get("duration_s", 0)),
                self._fixed(run.get("average_airspeed_ms")),
                str(run.get("samples", 0)),
                "EXPORTED" if run.get("exported") else "LOCAL",
            )
            for column, value in enumerate(values):
                item = QTableWidgetItem(value)
                item.setData(Qt.ItemDataRole.UserRole, run.get("id"))
                self.measurements_table.setItem(row, column, item)
        self.export_select.clear()
        self.export_select.addItem("Choose a completed run", "")
        for run in runs:
            if run.get("state") == "COMPLETED":
                self.export_select.addItem(f"{run.get('name')} · {self._time(run.get('timestamp'))}", run.get("id"))
        self.selected_run_id = selected_run_id if any(run.get("id") == selected_run_id for run in runs) else None
        if not self.selected_run_id:
            self.measurement_detail_card.hide()
        self.download_raw.setEnabled(bool(self.selected_run_id))
        self.download_processed.setEnabled(bool(self.selected_run_id))

    def _on_storage(self, data, error):
        if error:
            self._show_error(error)
            return
        self.local_space.setText(f"{data.get('local_free_bytes', 0) / 1e9:.1f} GB")
        self.usb_space.setText(
            f"{data.get('usb_free_bytes', 0) / 1e9:.1f} GB" if data.get("connected") else "Disconnected"
        )
        self.usb_space_note.setText(
            "SIMULATED USB · local test folder" if data.get("simulated") else "Physical USB mount"
        )
        self.unexported.setText(str(data.get("unexported", 0)))
        progress = data.get("progress", {})
        self.export_progress.setValue(int(progress.get("percent", 0)))
        self.export_message.setText(progress.get("message", "Ready to export"))
        if data.get("connected") and data.get("simulated"):
            usb = "SIM · CONNECTED"
        elif data.get("connected"):
            usb = "CONNECTED"
        else:
            usb = "DISCONNECTED"
        self.usb_status_text = f"USB storage · {usb}"
        self.button__export_selected.setEnabled(bool(data.get("connected")))
        self.button__export_all.setEnabled(bool(data.get("connected")))
        self.button__reconnect_usb.setVisible(bool(data.get("simulated")))

    def _select_run(self, row, _column):
        item = self.measurements_table.item(row, 0)
        identifier = item.data(Qt.ItemDataRole.UserRole) if item else None
        if not identifier:
            return
        self.selected_run_id = identifier
        self.measurement_detail_card.hide()
        self.download_raw.setEnabled(False)
        self.download_processed.setEnabled(False)

        def show_detail(data, error):
            if self.selected_run_id != identifier:
                return
            if error:
                self._show_error(error)
                return
            metadata = data["metadata"]
            self.measurement_detail_title.setText(metadata.get("name") or "Measurement details")
            exported = bool(metadata.get("exported"))
            self.measurement_export_badge.set_status(
                "EXPORTED" if exported else "LOCAL COPY", Tone.NORMAL if exported else Tone.INACTIVE
            )
            self.measurement_summary["average"].setText(f"{self._fixed(metadata.get('average_airspeed_ms'))} m/s")
            self.measurement_summary["duration"].setText(self._duration(metadata.get("duration_s")))
            self.measurement_summary["samples"].setText(f"{int(metadata.get('samples') or 0):,}")
            self.measurement_summary["target_rate"].setText(f"{metadata.get('recording_rate_hz') or '—'} Hz")
            self.measurement_summary["actual_rate"].setText(
                f"{self._fixed(metadata.get('actual_sample_rate_hz'), 1)} Hz"
            )
            self.measurement_metadata.setPlainText(json.dumps(metadata, indent=2, ensure_ascii=False))
            self._set_preview_table(self.measurement_raw_preview, data.get("raw", []))
            self._set_preview_table(self.measurement_processed_preview, data.get("processed", []))
            for section in self.measurement_sections:
                section.toggle.setChecked(False)
            self.measurement_detail_card.show()
            self.download_raw.setEnabled(True)
            self.download_processed.setEnabled(True)

        self._get("measurements/" + identifier, show_detail)

    @staticmethod
    def _set_preview_table(table, rows):
        if not rows:
            table.setColumnCount(1)
            table.setHorizontalHeaderLabels(("Data",))
            table.setRowCount(1)
            table.setItem(0, 0, QTableWidgetItem("No data available"))
            return
        headers = tuple(rows[0].keys())
        table.setColumnCount(len(headers))
        table.setRowCount(len(rows))
        table.setHorizontalHeaderLabels(headers)
        for row_index, row in enumerate(rows):
            for column, header in enumerate(headers):
                table.setItem(row_index, column, QTableWidgetItem(str(row.get(header, ""))))

    def _start_recording(self):
        self._post(
            "measurement/start",
            {
                "name": self.measurement_name.text().strip(),
                "recording_rate_hz": self.recording_rate_spin.value(),
            },
            self._action_result("Recording started · live Pitot data"),
        )

    def _download_run_file(self, filename):
        if not self.selected_run_id:
            self._show_error("Select a measurement before downloading its data.")
            return
        suggested = str(Path.home() / f"{self.selected_run_id}_{filename}")
        destination, _ = QFileDialog.getSaveFileName(
            self, "Save complete measurement data", suggested, "CSV files (*.csv)"
        )
        if not destination:
            return

        def done(error):
            if error:
                self._show_error(f"Could not download measurement data: {error}")
            else:
                self.file_status.setText(f"Complete sample file saved to {destination}")

        self.api.download(f"measurements/{self.selected_run_id}/files/{filename}", destination, done)

    def _stop_recording(self):
        self._post("measurement/stop", {}, self._action_result("Measurement saved", refresh=True))

    def _export_selected(self):
        identifier = self.export_select.currentData()
        if not identifier:
            self._show_error("Select a completed measurement")
            return
        self._post("storage/export/" + str(identifier), {}, self._action_result("Measurement exported", refresh=True))

    def _export_all(self):
        self._post("storage/export-all", {}, self._action_result("All completed measurements exported", refresh=True))

    def _eject(self):
        self._post("storage/eject", {}, self._action_result("Simulated USB safely ejected", refresh=True))

    def _reconnect_usb(self):
        self._post("storage/reconnect", {}, self._action_result("USB storage connected", refresh=True))

    def _toggle_flow_metrics(self, enabled):
        self._post("settings/flow-metrics", {"enabled": enabled}, self._flow_metrics_result(enabled))

    def _flow_metrics_result(self, requested):
        def done(data, error):
            if error:
                self.flow_toggle.blockSignals(True)
                self.flow_toggle.setChecked(not requested)
                self.flow_toggle.blockSignals(False)
                self._show_error(error)
                return
            self.config["flow_metrics_enabled"] = data.get("enabled", requested)

        return done

    def _action_result(self, message, refresh=False):
        def done(_data, error):
            if error:
                self._show_error(error)
                return
            self.file_status.setText(message)
            if refresh:
                self._refresh_data()

        return done

    # ------------------------------------------------------------------ dialogs and lifecycle

    def _show_error(self, message):
        QMessageBox.warning(self, "Windtunnel HMI", str(message))

    def closeEvent(self, event):
        """Confirm before closing during a recording, then stop all periodic work."""
        if (self.state.get("measurement") or {}).get("state") == "RECORDING":
            answer = QMessageBox.question(
                self,
                "Close Windtunnel HMI",
                "A measurement is still recording in the backend. Close the HMI anyway?\n"
                "The recording continues until it is stopped.",
                QMessageBox.StandardButton.Yes | QMessageBox.StandardButton.No,
                QMessageBox.StandardButton.No,
            )
            if answer != QMessageBox.StandardButton.Yes:
                event.ignore()
                return
        for timer in self.findChildren(QTimer):
            timer.stop()
        super().closeEvent(event)

    # ------------------------------------------------------------------ formatting

    @staticmethod
    def _fixed(value, digits=2):
        if value is None or value == "" or not isinstance(value, (float, int)):
            try:
                value = float(value)
            except (TypeError, ValueError):
                return "—"
        if not math.isfinite(value):
            return "—"
        return f"{value:.{digits}f}"

    @staticmethod
    def _duration(seconds):
        seconds = max(0, int(float(seconds or 0)))
        return f"{seconds // 60:02}:{seconds % 60:02}"

    @staticmethod
    def _time(value):
        if not value:
            return "—"
        try:
            return datetime.fromisoformat(value.replace("Z", "+00:00")).astimezone().strftime("%Y-%m-%d %H:%M:%S")
        except (ValueError, AttributeError):
            return str(value)


def main():
    app = QApplication(sys.argv)
    app.setApplicationName("Avans Windtunnel HMI")
    window = HMIWindow()
    window.showMaximized()
    return app.exec()


if __name__ == "__main__":
    raise SystemExit(main())
