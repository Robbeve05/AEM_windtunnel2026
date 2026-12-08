import json
import math
import re
import sys
import time
from datetime import datetime
from pathlib import Path

from PySide6.QtCore import QIODevice, QRegularExpression, QSaveFile, QSize, Qt, QTimer, QUrl
from PySide6.QtGui import (
    QColor,
    QFont,
    QIcon,
    QPainter,
    QPainterPath,
    QPalette,
    QPen,
    QPixmap,
    QRegularExpressionValidator,
)
from PySide6.QtNetwork import QNetworkAccessManager, QNetworkReply, QNetworkRequest
from PySide6.QtSvgWidgets import QSvgWidget
from PySide6.QtWidgets import (
    QApplication,
    QCheckBox,
    QComboBox,
    QDoubleSpinBox,
    QFileDialog,
    QFrame,
    QGridLayout,
    QHBoxLayout,
    QHeaderView,
    QLabel,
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

from backend.esp32 import can_select_mode, status_indication, wait_diagnostics
from backend.models import Config
from native_aerodynamics import AerodynamicAnalysisPanel, AerodynamicExperimentCard
from native_calibration import CalibrationPanel
from native_diagnostics import DiagnosticsPanel
from native_reynolds import ReynoldsSetpointWidget

RED = "#c8291e"
INK = "#181818"
MUTED = "#747474"
LINE = "#dededb"
CREAM = "#f6f6f4"
PANEL = "#1e2023"

PAGES = (
    ("overview", "◫", "Overview", "Tunnel overview", "A clear view of your flow. Every parameter, in real time."),
    ("raw", "≡", "Raw Data", "Raw sensor data", "Inspect the ESP32-S3 / ASPD-4525 telemetry frame."),
    (
        "cp",
        "⌁",
        "Aerodynamic Analysis",
        "Aerodynamic analysis",
        "Acquire pressure data, inspect Cp and compare sectional pressure coefficients.",
    ),
    ("measurements", "▤", "Measurements", "Measurements", "Record and review real pitot-tube measurements."),
    ("storage", "▱", "Storage", "Storage & export", "Keep data local and export complete runs when needed."),
    ("settings", "⚙", "Settings", "System settings", "Current acquisition configuration and hardware status."),
)


class Card(QFrame):
    """Native card: use Qt stylesheet borders, not QGraphicsDropShadowEffect.

    Qt graphics effects can stop compositing nested card contents after switching
    between large scrollable pages on Windows. Simple framed widgets render
    directly and remain visible when returning from Settings > Calibration.
    """

    def __init__(self, parent=None, accent=False):
        super().__init__(parent)
        self.setObjectName("card")
        self.setFrameShape(QFrame.Shape.StyledPanel)
        self.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)
        if accent:
            self.setProperty("accent", True)


class OperatorNumericInput(QLineEdit):
    """Plain native text input, independent of QAbstractSpinBox text painting.

    Accepts both decimal comma and decimal point. Actual numeric range is
    validated before a command may be sent to the backend.
    """

    def __init__(self, maximum, unit, parent=None):
        super().__init__(parent)
        self._maximum = float(maximum)
        self.setObjectName("operatorNumericInput")
        self.setAlignment(Qt.AlignmentFlag.AlignLeft | Qt.AlignmentFlag.AlignVCenter)
        self.setMaxLength(8)
        self.setValidator(QRegularExpressionValidator(QRegularExpression(r"\d{0,3}(?:[.,]\d{0,2})?"), self))
        self.setMinimumHeight(38)
        self.setPlaceholderText(f"0.00 {unit}")
        self.setClearButtonEnabled(True)
        # A local stylesheet overrides Windows dark-mode / inherited palette
        # without affecting global labels, buttons or safety indicators.
        self.setStyleSheet(
            "QLineEdit#operatorNumericInput {"
            " background-color: #ffffff; color: #17212b;"
            " border: 1px solid #cbd1d7; border-radius: 5px;"
            " padding: 7px 9px; font: 14px Arial;"
            " selection-background-color: #c8291e; selection-color: white;"
            "}"
            "QLineEdit#operatorNumericInput:focus { border: 2px solid #c8291e; }"
        )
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
        minimum = getattr(self, "minimum_value", 0.0)
        if not math.isfinite(value) or not minimum <= value <= self._maximum:
            raise ValueError(f"Enter a number between {minimum:g} and {self._maximum:g}.")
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
    def __init__(self, parent=None):
        super().__init__(parent)
        self.setMinimumHeight(130)
        self.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Expanding)
        self.points = []
        self.y_min = 0.0
        self.series = (("mean", "#2f3338", 2, True), ("speed", RED, 2.6, False))
        self.y_max = 45.0

    def set_points(self, points, y_max):
        self.points = points[-600:]
        self.y_max = max(1.0, float(y_max))
        self.update()

    def paintEvent(self, _event):
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        rect = self.rect().adjusted(60, 12, -16, -32)
        if rect.width() <= 0 or rect.height() <= 0:
            return
        painter.setFont(QFont("Arial", 9))
        painter.setPen(QPen(QColor(LINE), 1))
        for step in range(5):
            y = rect.top() + rect.height() * step / 4
            painter.drawLine(int(rect.left()), int(y), int(rect.right()), int(y))
            value = self.y_min + (self.y_max - self.y_min) * (1 - step / 4)
            painter.setPen(QColor("#666662"))
            painter.drawText(
                0, int(y - 9), 49, 18, Qt.AlignmentFlag.AlignRight | Qt.AlignmentFlag.AlignVCenter, f"{value:.0f}"
            )
            painter.setPen(QPen(QColor(LINE), 1))
        for step in range(5):
            x = rect.left() + rect.width() * step / 4
            painter.setPen(QColor("#777772"))
            painter.drawText(
                int(x - 20), self.height() - 24, 40, 16, Qt.AlignmentFlag.AlignCenter, f"-{60 - step * 15}s"
            )
        if not self.points:
            painter.setPen(QColor("#7f7f7a"))
            painter.drawText(rect, Qt.AlignmentFlag.AlignCenter, "Waiting for valid flow data")
            return

        def path_for(key):
            points = []
            newest = self.points[-1]["t"]
            for item in self.points:
                value = item.get(key)
                if value is None:
                    points.append(None)
                    continue
                x = rect.left() + rect.width() * max(0.0, min(1.0, 1 - (newest - item["t"]) / 60))
                y = rect.bottom() - rect.height() * max(
                    0.0, min(1.0, (float(value) - self.y_min) / (self.y_max - self.y_min))
                )
                points.append((x, y))
            return points

        painter.save()
        painter.setClipRect(rect)
        for key, color, width, dashed in self.series:
            points = path_for(key)
            pen = QPen(QColor(color), width)
            if dashed:
                pen.setStyle(Qt.PenStyle.DashLine)
            pen.setCapStyle(Qt.PenCapStyle.RoundCap)
            pen.setJoinStyle(Qt.PenJoinStyle.RoundJoin)
            painter.setPen(pen)
            previous = None
            for current in points:
                if current is None:
                    previous = None
                elif previous is not None:
                    painter.drawLine(int(previous[0]), int(previous[1]), int(current[0]), int(current[1]))
                    previous = current
                else:
                    previous = current
        painter.restore()


class AirfoilDiagram(QWidget):
    def __init__(self, parent=None):
        super().__init__(parent)
        self.setMinimumHeight(70)
        self.setMaximumHeight(70)
        self.setMinimumWidth(240)

    def paintEvent(self, _event):
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        width, height = self.width(), self.height()
        for start, first, second, end in (
            ((0, 0.18), (0.28, 0.22), (0.48, 0.10), (1, 0.18)),
            ((0, 0.36), (0.30, 0.37), (0.48, 0.27), (1, 0.36)),
            ((0, 0.70), (0.32, 0.72), (0.50, 0.84), (1, 0.70)),
            ((0, 0.89), (0.36, 0.92), (0.66, 0.88), (1, 0.89)),
        ):
            path = QPainterPath()
            path.moveTo(start[0] * width, start[1] * height)
            path.cubicTo(
                first[0] * width,
                first[1] * height,
                second[0] * width,
                second[1] * height,
                end[0] * width,
                end[1] * height,
            )
            painter.setPen(QPen(QColor("#d5d5d1"), 1))
            painter.drawPath(path)

        foil = QPainterPath()
        foil.moveTo(0.12 * width, 0.59 * height)
        foil.cubicTo(0.26 * width, 0.20 * height, 0.73 * width, 0.40 * height, 0.91 * width, 0.56 * height)
        foil.cubicTo(0.68 * width, 0.67 * height, 0.35 * width, 0.77 * height, 0.12 * width, 0.59 * height)
        painter.setPen(QPen(QColor(RED), 1.5))
        painter.setBrush(QColor(200, 41, 30, 24))
        painter.drawPath(foil)
        painter.setPen(QPen(QColor("#92928d"), 1, Qt.PenStyle.DashLine))
        painter.drawLine(int(0.06 * width), int(0.60 * height), int(0.95 * width), int(0.60 * height))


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

    def __init__(self, target, parent=None):
        super().__init__(parent)
        self.target = target
        self._drag_start = None
        self.setObjectName("verticalResizeHandle")
        self.setFixedHeight(10)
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
            self.target.setFixedHeight(max(140, min(900, round(height + event.globalPosition().y() - y))))
            event.accept()
        else:
            super().mouseMoveEvent(event)

    def mouseReleaseEvent(self, event):
        self._drag_start = None
        super().mouseReleaseEvent(event)


class HMIWindow(QMainWindow):
    def __init__(self):
        super().__init__()
        # Keep the light workspace independent of the Windows dark-mode palette.
        palette = self.palette()
        for role, color in (
            (QPalette.ColorRole.Window, CREAM),
            (QPalette.ColorRole.Base, "#ffffff"),
            (QPalette.ColorRole.Text, INK),
            (QPalette.ColorRole.WindowText, INK),
            (QPalette.ColorRole.Button, "#ffffff"),
            (QPalette.ColorRole.ButtonText, INK),
            (QPalette.ColorRole.PlaceholderText, "#666662"),
        ):
            palette.setColor(role, QColor(color))
        self.setPalette(palette)
        self.setWindowTitle("Avans Windtunnel · HMI")
        self.resize(1600, 950)
        self.setMinimumSize(1120, 700)
        self.network = QNetworkAccessManager(self)
        # Load the same validated config/config.json used by FastAPI before
        # building the native interface, even if no backend is connected.
        configuration_file = Path(__file__).resolve().parent / "config" / "config.json"
        self.config = Config.model_validate_json(configuration_file.read_text(encoding="utf-8")).model_dump()
        self.state = {}
        self.page_key = "overview"
        self.poll_busy = False
        self.history = []
        self.last_events = None
        self.last_refresh = 0.0
        self.last_sample_timestamp = None
        self.selected_run_id = None
        self._indicator_color = "#808080"
        self._indicator_blink = False
        self._indicator_label = "UNKNOWN"
        self._indicator_detail = "Awaiting ESP32 telemetry"
        self._indicator_epoch = time.monotonic()
        self._last_status_ok = 0.0
        self._build_ui()
        self._apply_style()
        # Enforce 10–50 Hz from the local JSON before the async API reply.
        self._on_config(self.config, None)
        self.config_source = "local"
        self.indicator_timer = QTimer(self)
        self.indicator_timer.timeout.connect(self._tick_indicator)
        self.indicator_timer.start(150)
        self.timer = QTimer(self)
        self.timer.timeout.connect(self._poll)
        self.timer.start(100)
        self.clock_timer = QTimer(self)
        self.clock_timer.timeout.connect(lambda: self.clock.setText(datetime.now().strftime("%H:%M:%S")))
        self.clock_timer.start(1000)
        self._get("config", self._on_config)
        self._get("status", self._on_status)

    def _build_ui(self):
        root = QWidget()
        self.setCentralWidget(root)
        layout = QHBoxLayout(root)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(0)
        self.main_splitter = QSplitter(Qt.Orientation.Horizontal)
        self.main_splitter.setObjectName("workspaceSplitter")
        self.main_splitter.setChildrenCollapsible(False)
        self.main_splitter.setHandleWidth(8)
        layout.addWidget(self.main_splitter)

        self.navigation = QWidget()
        self.navigation.setObjectName("navigation")
        self.navigation.setMinimumWidth(200)
        nav_layout = QVBoxLayout(self.navigation)
        nav_layout.setContentsMargins(14, 20, 14, 15)
        nav_layout.setSpacing(8)
        logo = QSvgWidget(str(Path(__file__).resolve().parent / "static" / "avans-wordmark.svg"))
        logo.setFixedSize(132, 52)
        brand = QLabel("WINDTUNNEL\nAEROSPACE ENGINEERING")
        brand.setObjectName("brand")
        brand.setWordWrap(True)
        nav_layout.addWidget(logo)
        nav_layout.addWidget(brand)
        nav_layout.addSpacing(18)
        workspace_label = QLabel("☰   WORKSPACE")
        workspace_label.setObjectName("navSection")
        nav_layout.addWidget(workspace_label)
        self.nav_buttons = {}
        for key, icon, title, _heading, _description in PAGES:
            button = QPushButton(title)
            button.setObjectName("navButton")
            button.setCheckable(True)
            button.setAccessibleName(title)
            button.setIcon(self._navigation_icon(icon))
            button.setIconSize(QSize(20, 20))
            button.clicked.connect(lambda checked=False, name=key: self._show_page(name))
            nav_layout.addWidget(button)
            self.nav_buttons[key] = button
        nav_layout.addStretch(1)
        self.exit_button = QPushButton("⏻    Exit HMI")
        self.exit_button.setObjectName("exitButton")
        self.exit_button.clicked.connect(self.close)
        nav_layout.addWidget(self.exit_button)
        self.hardware_mode_badge = QLabel("ESP32 ETHERNET")
        self.hardware_mode_badge.setObjectName("hardwareModeBadge")
        nav_layout.addWidget(self.hardware_mode_badge)
        facility_label = QLabel("Avans windtunnel test facility\nSUPERVISORY HMI · 2026")
        facility_label.setObjectName("facilityLabel")
        nav_layout.addWidget(facility_label)
        self.main_splitter.addWidget(self.navigation)

        center = QWidget()
        center.setObjectName("center")
        center.setMinimumWidth(420)
        center_layout = QVBoxLayout(center)
        center_layout.setContentsMargins(0, 0, 0, 0)
        center_layout.setSpacing(0)
        header = QWidget()
        header.setObjectName("header")
        header_layout = QHBoxLayout(header)
        header_layout.setContentsMargins(22, 0, 22, 0)
        self.connection = QLabel("CONNECTING")
        self.connection.setObjectName("tagAmber")
        self.clock = QLabel("--:--:--")
        header_caption = QLabel("AVANS HOGESCHOOL   /   AEROSPACE ENGINEERING   /   WINDTUNNEL 2026")
        header_caption.setWordWrap(True)
        header_layout.addWidget(header_caption)
        header_layout.addStretch(1)
        # Always-visible, non-safety signal tower for the physical tunnel.
        self.status_lamp = QLabel("●")
        self.status_lamp.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.status_lamp.setFixedWidth(74)
        self.status_lamp.setAccessibleName("Windtunnel status indicator")
        self.status_lamp.setToolTip("ESP32 status UNKNOWN")
        self.status_label = QLabel("UNKNOWN")
        self.status_label.setMinimumWidth(82)
        self.status_label.setToolTip("Waiting for fresh ESP32 telemetry")
        header_layout.addWidget(self.status_lamp)
        header_layout.addWidget(self.status_label)
        header_layout.addWidget(self.connection)
        header_layout.addWidget(self.clock)
        center_layout.addWidget(header)

        main = QWidget()
        main_layout = QVBoxLayout(main)
        main_layout.setContentsMargins(20, 14, 20, 8)
        main_layout.setSpacing(12)
        heading = QHBoxLayout()
        heading_left = QVBoxLayout()
        self.section_number = QLabel("FLIGHT DECK / 01")
        self.section_number.setObjectName("eyebrow")
        self.page_title = QLabel("Tunnel overview")
        self.page_title.setObjectName("pageTitle")
        self.page_description = QLabel(PAGES[0][4])
        self.page_description.setObjectName("muted")
        heading_left.setSpacing(0)
        heading_left.addWidget(self.section_number)
        heading_left.addWidget(self.page_title)
        heading_left.addWidget(self.page_description)
        heading.addLayout(heading_left)
        heading.addStretch(1)
        self.mode_tag = QLabel("WAITING FOR ESP32")
        self.mode_tag.setObjectName("tagAmber")
        heading.addWidget(self.mode_tag, 0, Qt.AlignmentFlag.AlignVCenter)
        main_layout.addLayout(heading)
        self.pages = ContentPageStack()
        self._build_overview()
        self._build_raw()
        self._build_cp()
        self._build_measurements()
        self._build_storage()
        self._build_settings()
        main_layout.addWidget(self.pages, 1)
        footer = QLabel(
            "AVANS HOGESCHOOL   /   WINDTUNNEL 2026                         AEROSPACE ENGINEERING · LOCAL DATA ACQUISITION"
        )
        self.footer = footer
        footer.setObjectName("footer")
        main_layout.addWidget(footer)
        center_layout.addWidget(main, 1)
        self.main_splitter.addWidget(center)

        self.right = QWidget()
        self.right.setObjectName("rightSidebar")
        right_layout = QVBoxLayout(self.right)
        right_layout.setContentsMargins(16, 16, 16, 16)
        right_layout.setSpacing(9)
        eyebrow = QLabel("SYSTEM & DEVELOPMENT")
        eyebrow.setObjectName("eyebrow")
        right_layout.addWidget(eyebrow)
        tunnel_heading = self._heading("Wind tunnel")
        tunnel_heading.setObjectName("sidebarTitle")
        right_layout.addWidget(tunnel_heading)
        tunnel_status = QHBoxLayout()
        self.tunnel_badge = QLabel("UNKNOWN")
        self.tunnel_badge.setObjectName("tagAmber")
        tunnel_status.addWidget(self.tunnel_badge)
        tunnel_status.addWidget(QLabel("Fan / VFD control"))
        tunnel_status.addStretch(1)
        right_layout.addLayout(tunnel_status)
        control = QWidget()
        control.setObjectName("development")
        control_layout = QVBoxLayout(control)
        control_layout.setContentsMargins(10, 9, 10, 9)
        control_layout.setSpacing(6)
        control_label = QLabel("AIRSPEED SETPOINT · m/s")
        control_label.setObjectName("smallLabel")
        self.tunnel_state_detail = QLabel("ESP32 telemetry unavailable. Fan may still rotate.")
        self.tunnel_state_detail.setObjectName("safetyNote")
        self.tunnel_state_detail.setWordWrap(True)
        self.tunnel_state_detail.setMinimumHeight(35)
        self.waiting_for_heading = QLabel("Controller diagnostics:")
        self.waiting_for_heading.setObjectName("smallLabel")
        self.waiting_for_text = QLabel("Detailed WAIT diagnostics unavailable.")
        self.waiting_for_text.setObjectName("safetyNote")
        self.waiting_for_text.setWordWrap(True)
        self.waiting_for_heading.setVisible(False)
        self.waiting_for_text.setVisible(False)
        self.diagnostics_toggle = QCheckBox("System Diagnostics")
        self.diagnostics_toggle.setChecked(False)
        self.diagnostics_text = DiagnosticsPanel()
        self.diagnostics_text.setFixedHeight(270)
        self.diagnostics_text.setVisible(False)
        self.diagnostics_toggle.toggled.connect(self.diagnostics_text.setVisible)
        self.diagnostics_resize = VerticalResizeHandle(self.diagnostics_text)
        self.diagnostics_resize.setVisible(False)
        self.diagnostics_toggle.toggled.connect(self.diagnostics_resize.setVisible)
        # A simple text editor is more reliable than QDoubleSpinBox in the
        # styled dark Windows sidebar; units are in the label above.
        self.setpoint_spin = OperatorNumericInput(40.0, "m/s")
        self.setpoint_spin.setToolTip(
            "Enter a desired airflow velocity in m/s. Applying requires a connected ESP32 in AUTO mode."
        )
        self.setpoint_initialized = False
        # A locally selected mode is only a draft until the ESP32 confirms it.
        self._mode_draft = False
        self.setpoint_apply = QPushButton("Apply setpoint")
        self.setpoint_apply.setEnabled(False)
        self.setpoint_apply.clicked.connect(self._apply_setpoint)
        self.setpoint_spin.textChanged.connect(lambda _: self._refresh_mode_controls())
        self.mode_select = QComboBox()
        self.mode_select.addItems(["AUTO", "MANUAL", "AUTO — Reynolds number"])
        self.mode_select.setToolTip("AUTO: Pitot airspeed feedback control. MANUAL: V20 frequency command.")
        self.mode_apply = QPushButton("Apply mode")
        self.mode_apply.setEnabled(False)
        self.mode_apply.setToolTip(
            "AUTO regulates Pitot airspeed; MANUAL commands V20 frequency with a smooth ramp. Changes require READY."
        )
        self.mode_apply.clicked.connect(self._apply_mode)
        self.manual_hz = OperatorNumericInput(50.0, "Hz")
        self.manual_hz.setToolTip("Enter a V20 frequency from 0 to 50 Hz. Applying requires MANUAL mode.")
        self.manual_apply = QPushButton("Apply frequency")
        self.manual_apply.setEnabled(False)
        self.manual_apply.clicked.connect(self._apply_hz)
        self.manual_hz.textChanged.connect(lambda _: self._refresh_mode_controls())
        self.vfd_status_text = QLabel("VFD: UNKNOWN")
        self.vfd_status_text.setObjectName("hint")
        self.vfd_status_text.setWordWrap(True)
        self.timing_status_text = QLabel("Control cycle: awaiting telemetry")
        self.timing_status_text.setObjectName("hint")
        self.timing_status_text.setWordWrap(True)
        control_layout.addWidget(self.tunnel_state_detail)
        control_layout.addWidget(self.waiting_for_heading)
        control_layout.addWidget(self.waiting_for_text)
        control_layout.addWidget(self.diagnostics_toggle)
        control_layout.addWidget(self.diagnostics_text)
        control_layout.addWidget(self.diagnostics_resize)
        mode_label = QLabel("CONTROL MODE")
        mode_label.setObjectName("smallLabel")
        control_layout.addWidget(mode_label)
        control_layout.addWidget(self.mode_select)
        control_layout.addWidget(self.mode_apply)
        self.mode_explanation = QLabel(
            "AUTO regulates airspeed using the Pitot sensor. MANUAL commands the V20 frequency."
        )
        self.mode_explanation.setObjectName("controlHelp")
        self.mode_explanation.setWordWrap(True)
        control_layout.addWidget(self.mode_explanation)
        # Only show inputs appropriate to the selected control mode.
        # This is UI presentation only; selecting a mode never sends a command.
        self.mode_value_stack = ControlInputStack()
        auto_page = QWidget()
        auto_layout = QVBoxLayout(auto_page)
        auto_layout.setContentsMargins(0, 0, 0, 0)
        auto_layout.setSpacing(6)
        auto_layout.addWidget(control_label)
        auto_layout.addWidget(self.setpoint_spin)
        auto_layout.addWidget(self.setpoint_apply)
        self.mode_value_stack.addWidget(auto_page)
        manual_page = QWidget()
        manual_layout = QVBoxLayout(manual_page)
        manual_layout.setContentsMargins(0, 0, 0, 0)
        manual_layout.setSpacing(6)
        frequency_label = QLabel("MANUAL FAN FREQUENCY · Hz")
        frequency_label.setObjectName("smallLabel")
        manual_layout.addWidget(frequency_label)
        manual_layout.addWidget(self.manual_hz)
        manual_layout.addWidget(self.manual_apply)
        self.mode_value_stack.addWidget(manual_page)
        self.reynolds_widget = ReynoldsSetpointWidget(self._refresh_mode_controls, self._apply_reynolds)
        self.mode_value_stack.addWidget(self.reynolds_widget)
        self.mode_value_stack.setCurrentIndex(0)
        self.mode_select.currentTextChanged.connect(self._on_mode_selection_changed)
        control_layout.addSpacing(7)
        control_layout.addWidget(self.mode_value_stack)
        self.input_validation = QLabel("")
        self.input_validation.setWordWrap(True)
        self.input_validation.setStyleSheet("color:#ffb3a7; font-size:11px; font-weight:600;")
        control_layout.addWidget(self.input_validation)
        self.control_lock_reason = QLabel(
            "Waiting for ESP32 connection. Values can be entered, but commands are locked."
        )
        self.control_lock_reason.setObjectName("controlLockReason")
        self.control_lock_reason.setWordWrap(True)
        control_layout.addWidget(self.control_lock_reason)
        control_layout.addWidget(self.vfd_status_text)
        control_layout.addWidget(self.timing_status_text)
        right_layout.addWidget(control)
        readings = QHBoxLayout()
        self.side_speed = self._side_reading(readings, "LIVE AIRSPEED")
        self.side_stability = self._side_reading(readings, "FLOW STABILITY")
        right_layout.addLayout(readings)
        self.health_card = Card()
        self.health_card.setProperty("section", True)
        health_layout = QVBoxLayout(self.health_card)
        health_layout.setContentsMargins(0, 10, 0, 0)
        health_layout.setSpacing(3)
        health_heading = QHBoxLayout()
        health_heading.addWidget(self._heading("System health"))
        health_heading.addStretch(1)
        hardware_badge = QLabel("HW")
        hardware_badge.setObjectName("hardwareBadge")
        health_heading.addWidget(hardware_badge)
        health_layout.addLayout(health_heading)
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
            row.setContentsMargins(0, 0, 0, 0)
            row.setSpacing(0)
            description = QLabel(label)
            description.setObjectName("healthLabel")
            row.addWidget(description)
            value = QLabel("CHECKING")
            value.setObjectName("healthValue")
            value.setAlignment(Qt.AlignmentFlag.AlignRight)
            row.addWidget(value)
            health_layout.addLayout(row)
            self.health_labels[key] = value
        # Retain the USB status for tooltips; details belong in Storage.
        self.usb_health = QLabel("USB storage · CHECKING", self.health_card)
        self.usb_health.hide()
        right_layout.addWidget(self.health_card)
        warning_card = Card()
        warning_card.setProperty("section", True)
        warning_layout = QVBoxLayout(warning_card)
        warning_layout.setContentsMargins(0, 10, 0, 0)
        warning_layout.setSpacing(8)
        warning_layout.addWidget(self._heading("Warnings & development"))
        warning_notice = QFrame()
        warning_notice.setObjectName("warningNotice")
        notice_layout = QVBoxLayout(warning_notice)
        notice_layout.setContentsMargins(8, 7, 8, 7)
        notice_layout.setSpacing(0)
        self.warnings = QLabel("Waiting for ESP32 pitot data")
        self.warnings.setObjectName("warningText")
        self.warnings.setWordWrap(True)
        notice_layout.addWidget(self.warnings)
        warning_layout.addWidget(warning_notice)
        right_layout.addWidget(warning_card)
        event_card = Card()
        event_card.setProperty("section", True)
        event_layout = QVBoxLayout(event_card)
        event_layout.setContentsMargins(0, 10, 0, 0)
        event_layout.setSpacing(8)
        event_heading = QHBoxLayout()
        event_heading.addWidget(self._heading("Event log"))
        event_heading.addStretch(1)
        latest_events = QLabel("LATEST")
        latest_events.setObjectName("sidebarHint")
        event_heading.addWidget(latest_events)
        event_layout.addLayout(event_heading)
        self.event_list = QWidget()
        self.event_list.setObjectName("eventList")
        self.event_list_layout = QVBoxLayout(self.event_list)
        self.event_list_layout.setContentsMargins(3, 0, 0, 0)
        self.event_list_layout.setSpacing(0)
        self.event_list_layout.addStretch(1)
        event_scroll = QScrollArea()
        event_scroll.setObjectName("eventScroll")
        event_scroll.setWidgetResizable(True)
        event_scroll.setFrameShape(QFrame.Shape.NoFrame)
        event_scroll.setWidget(self.event_list)
        event_layout.addWidget(event_scroll, 1)
        right_layout.addWidget(event_card, 1)
        self.right_scroll = QScrollArea()
        self.right_scroll.setObjectName("rightSidebarScroll")
        self.right_scroll.setWidgetResizable(True)
        self.right_scroll.setFrameShape(QFrame.Shape.NoFrame)
        self.right_scroll.setHorizontalScrollBarPolicy(Qt.ScrollBarPolicy.ScrollBarAlwaysOff)
        self.right_scroll.setMinimumWidth(280)
        self.right_scroll.setWidget(self.right)
        self.main_splitter.addWidget(self.right_scroll)
        self.main_splitter.setStretchFactor(0, 0)
        self.main_splitter.setStretchFactor(1, 1)
        self.main_splitter.setStretchFactor(2, 0)
        self.main_splitter.setSizes([220, 1000, 380])
        for index in (1, 2):
            self.main_splitter.handle(index).setToolTip("Drag left or right to resize panels")
        self._show_page("overview")

    def _heading(self, text):
        label = QLabel(text)
        label.setObjectName("cardHeading")
        return label

    @staticmethod
    def _navigation_icon(glyph):
        icon = QIcon()
        for color, state in (
            (QColor("#ffffff"), QIcon.State.Off),
            (QColor(RED), QIcon.State.On),
        ):
            pixmap = QPixmap(24, 24)
            pixmap.fill(Qt.GlobalColor.transparent)
            painter = QPainter(pixmap)
            painter.setRenderHint(QPainter.RenderHint.Antialiasing)
            painter.setFont(QFont("Arial", 16))
            painter.setPen(color)
            painter.drawText(pixmap.rect(), Qt.AlignmentFlag.AlignCenter, glyph)
            painter.end()
            icon.addPixmap(pixmap, QIcon.Mode.Normal, state)
        return icon

    def _side_reading(self, layout, title):
        box = QVBoxLayout()
        label = QLabel(title)
        label.setObjectName("smallLabel")
        value = QLabel("—")
        value.setObjectName("sideValue")
        box.addWidget(label)
        box.addWidget(value)
        layout.addLayout(box)
        return value

    def _card(self, layout, title=None, subtitle=None):
        card = Card()
        box = QVBoxLayout(card)
        box.setContentsMargins(16, 14, 16, 14)
        box.setSpacing(8)
        if title:
            box.addWidget(self._heading(title))
        if subtitle:
            label = QLabel(subtitle)
            label.setObjectName("muted")
            box.addWidget(label)
        layout.addWidget(card)
        return card, box

    def _metric(self, parent_layout, title, unit, key, accent=False):
        card = Card(accent=accent)
        box = QVBoxLayout(card)
        box.setContentsMargins(17, 12, 17, 10)
        box.setSpacing(4)
        label = QLabel(title.upper())
        label.setObjectName("smallLabel")
        value = QLabel("—")
        value.setObjectName("metricValueRed" if accent else "metricValue")
        value_row = QHBoxLayout()
        value_row.setSpacing(6)
        value_row.addWidget(value, 0, Qt.AlignmentFlag.AlignVCenter)
        if unit:
            unit_label = QLabel(unit)
            unit_label.setObjectName("metricUnit")
            value_row.addWidget(unit_label, 0, Qt.AlignmentFlag.AlignVCenter)
            setattr(self, f"{key}_unit", unit_label)
        value_row.addStretch(1)
        note = QLabel("")
        note.setObjectName("hint")
        box.addWidget(label)
        box.addLayout(value_row)
        box.addWidget(note)
        parent_layout.addWidget(card)
        setattr(self, key, value)
        setattr(self, f"{key}_note", note)

    def _build_overview(self):
        # Use a scrollable overview content widget so the cards remain visible
        # across Windows DPI scaling and QStackedWidget page switches.
        page = QScrollArea()
        page.setObjectName("overviewScroll")
        page.setFrameShape(QFrame.Shape.NoFrame)
        page.setWidgetResizable(True)
        self.overview_content = QWidget()
        self.overview_content.setObjectName("overviewContent")
        layout = QVBoxLayout(self.overview_content)
        layout.setContentsMargins(1, 1, 9, 1)
        layout.setSpacing(12)
        self.metrics_widget = QWidget()
        self.metrics_widget.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Fixed)
        metrics = QHBoxLayout(self.metrics_widget)
        metrics.setContentsMargins(0, 0, 0, 0)
        metrics.setSpacing(12)
        self._metric(metrics, "Airspeed", "m/s", "airspeed", True)
        self._metric(metrics, "Dynamic pressure", "Pa", "dynamic")
        self._metric(metrics, "Flow stability", "%", "stability")
        self._metric(metrics, "Temperature", "°C", "temperature")
        self.airspeed.setText("0.00")
        self.dynamic.setText("0.0")
        layout.addWidget(self.metrics_widget)
        self.chart_card = Card()
        self.chart_card.setObjectName("chartCard")
        chart_layout = QVBoxLayout(self.chart_card)
        chart_layout.setContentsMargins(14, 12, 14, 10)
        chart_layout.setSpacing(5)
        chart_heading = QHBoxLayout()
        chart_title = QVBoxLayout()
        chart_title.setSpacing(1)
        chart_title.addWidget(self._heading("Flow velocity"))
        chart_subtitle = QLabel("Live pitot-tube airspeed with 5 s rolling mean")
        chart_subtitle.setObjectName("muted")
        chart_title.addWidget(chart_subtitle)
        chart_heading.addLayout(chart_title)
        chart_heading.addStretch(1)
        legend = QHBoxLayout()
        legend.setSpacing(5)
        actual_line = QFrame()
        actual_line.setObjectName("actualLegendLine")
        actual_line.setFixedSize(18, 3)
        legend.addWidget(actual_line)
        actual_label = QLabel("Actual")
        actual_label.setObjectName("chartLegendText")
        legend.addWidget(actual_label)
        mean_line = QFrame()
        mean_line.setObjectName("meanLegendLine")
        mean_line.setFixedSize(18, 2)
        legend.addSpacing(5)
        legend.addWidget(mean_line)
        mean_label = QLabel("5 s mean")
        mean_label.setObjectName("chartLegendText")
        legend.addWidget(mean_label)
        latest = QLabel("LAST 60 S")
        latest.setObjectName("tagMuted")
        legend.addSpacing(5)
        legend.addWidget(latest)
        chart_heading.addLayout(legend)
        chart_layout.addLayout(chart_heading)
        self.chart = FlowChart()
        chart_layout.addWidget(self.chart, 1)
        chart_footer = QWidget()
        chart_footer.setObjectName("chartFooter")
        chart_footer_layout = QHBoxLayout(chart_footer)
        chart_footer_layout.setContentsMargins(0, 6, 0, 0)
        chart_footer_layout.setSpacing(0)
        velocity_label = QLabel("VELOCITY")
        velocity_label.setObjectName("chartFooterLabel")
        velocity_unit = QLabel("m/s")
        velocity_unit.setObjectName("chartFooterValue")
        chart_footer_layout.addWidget(velocity_label)
        chart_footer_layout.addWidget(velocity_unit)
        chart_footer_layout.addStretch(1)
        self.stream_note = QLabel("Waiting for telemetry")
        self.stream_note.setObjectName("hint")
        chart_footer_layout.addWidget(self.stream_note)
        chart_layout.addWidget(chart_footer)
        layout.addWidget(self.chart_card)

        self.overview_bottom = QWidget()
        bottom = QHBoxLayout(self.overview_bottom)
        bottom.setContentsMargins(0, 0, 0, 0)
        bottom.setSpacing(12)
        self.recording_card = Card()
        self.recording_card.setSizePolicy(QSizePolicy.Policy.Ignored, QSizePolicy.Policy.Preferred)
        recording = QVBoxLayout(self.recording_card)
        recording.setContentsMargins(16, 14, 16, 14)
        recording.setSpacing(8)
        recording_heading = QHBoxLayout()
        recording_eyebrow = QLabel("EXPERIMENT MANAGER")
        recording_eyebrow.setObjectName("eyebrow")
        self.measurement_badge = QLabel("IDLE")
        self.measurement_badge.setObjectName("tagMuted")
        self.measurement_badge.setSizePolicy(QSizePolicy.Policy.Fixed, QSizePolicy.Policy.Fixed)
        recording_title = QVBoxLayout()
        recording_title.setSpacing(0)
        recording_title.addWidget(recording_eyebrow)
        recording_title.addWidget(self._heading("Measurement recording"))
        recording_heading.setSpacing(8)
        recording_heading.addLayout(recording_title)
        recording_heading.addStretch(1)
        recording_heading.addWidget(self.measurement_badge, 0, Qt.AlignmentFlag.AlignTop)
        recording.addLayout(recording_heading)
        bottom.addWidget(self.recording_card, 6)
        measurement_fields = QHBoxLayout()
        measurement_label = QLabel("Measurement name")
        measurement_label.setObjectName("formLabel")
        measurement_fields.addWidget(measurement_label)
        measurement_fields.addStretch(1)
        measurement_fields.addWidget(QLabel("Record rate (Hz)"))
        self.recording_rate_spin = QSpinBox()
        self.recording_rate_spin.setRange(1, 100)
        self.recording_rate_spin.setSingleStep(1)
        self.recording_rate_spin.setSuffix(" Hz")
        self.recording_rate_spin.setValue(25)
        self.recording_rate_spin.setFixedWidth(100)
        measurement_fields.addWidget(self.recording_rate_spin)
        recording.addLayout(measurement_fields)
        self.measurement_name = QLineEdit()
        self.measurement_name.setObjectName("measurementName")
        self.measurement_name.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Fixed)
        self.measurement_name.setMinimumWidth(0)
        self.measurement_name.setPlaceholderText("e.g. NACA0012_AOA5_Run01")
        self.measurement_name.setMaxLength(80)
        recording.addWidget(self.measurement_name)
        recording_hint = QLabel(
            "Recording rate selects how often new Pitot data is saved; the ESP32 supplies about 20 unique samples/s."
        )
        recording_hint.setObjectName("recordingHint")
        recording.addWidget(recording_hint)
        stats = QHBoxLayout()
        stats.setSpacing(10)
        self.elapsed = QLabel("00:00")
        self.samples = QLabel("0")
        self.sample_rate = QLabel("— Hz")
        for title, value in (("ELAPSED", self.elapsed), ("SAMPLES", self.samples), ("ACTUAL RATE", self.sample_rate)):
            column = QVBoxLayout()
            column.setSpacing(2)
            stat_label = QLabel(title)
            stat_label.setObjectName("recordStatLabel")
            value.setObjectName("recordStatValue")
            column.addWidget(stat_label)
            column.addWidget(value)
            stats.addLayout(column)
        recording.addLayout(stats)
        buttons = QHBoxLayout()
        self.record_start = QPushButton("● Start measurement")
        self.record_start.setObjectName("primaryButton")
        self.record_start.setProperty("compact", True)
        self.record_start.clicked.connect(self._start_recording)
        self.record_stop = QPushButton("■ Stop & save")
        self.record_stop.setObjectName("recordStopButton")
        self.record_stop.clicked.connect(self._stop_recording)
        self.record_start.setSizePolicy(QSizePolicy.Policy.Fixed, QSizePolicy.Policy.Fixed)
        self.record_stop.setSizePolicy(QSizePolicy.Policy.Fixed, QSizePolicy.Policy.Fixed)
        self.record_start.setMinimumWidth(0)
        self.record_stop.setMinimumWidth(0)
        buttons.addWidget(self.record_start)
        buttons.addWidget(self.record_stop)
        buttons.addStretch(1)
        recording.addLayout(buttons)
        self.file_status = QLabel("Connect ESP32-S3 via Ethernet to record.")
        self.file_status.setObjectName("hint")
        recording.addWidget(self.file_status)

        self.operating_card = Card()
        self.operating_card.setSizePolicy(QSizePolicy.Policy.Ignored, QSizePolicy.Policy.Preferred)
        operating = QVBoxLayout(self.operating_card)
        operating.setContentsMargins(16, 14, 16, 14)
        operating.setSpacing(4)
        eyebrow = QLabel("OPERATING POINT")
        eyebrow.setObjectName("eyebrow")
        operating.addWidget(eyebrow)
        operating.addWidget(self._heading("Current pitot measurement"))
        operating.addWidget(AirfoilDiagram())
        self.operating_grid = QGridLayout()
        self.operating_grid.setHorizontalSpacing(14)
        self.operating_grid.setVerticalSpacing(6)
        self.operating_values = {}
        fields = (
            ("5 S MEAN", "— m/s"),
            ("VARIATION σ", "— m/s"),
            ("5 S MIN / MAX", "—"),
            ("ANGLE OF ATTACK", "IN DEVELOPMENT"),
            ("FAN / VFD CONTROL", "LIVE ESP32 STATUS"),
            ("REYNOLDS NUMBER", "—"),
        )
        for index, (title, text) in enumerate(fields):
            cell_widget = QWidget()
            cell_widget.setObjectName("operatingCell")
            cell = QVBoxLayout(cell_widget)
            cell.setContentsMargins(0, 8, 0, 0)
            cell.setSpacing(4)
            label = QLabel(title)
            label.setObjectName("smallLabel")
            value = QLabel(text)
            value.setObjectName("developmentText" if text == "IN DEVELOPMENT" else "operatingValue")
            if text == "IN DEVELOPMENT":
                value.setSizePolicy(QSizePolicy.Policy.Maximum, QSizePolicy.Policy.Fixed)
            cell.addWidget(label)
            cell.addWidget(value)
            self.operating_grid.addWidget(cell_widget, index // 2, index % 2)
            self.operating_values[title] = value
        operating.addLayout(self.operating_grid)
        hint = QLabel("Live values are derived from the ESP32-connected Pitot pressure sensor.")
        hint.setObjectName("hint")
        operating.addWidget(hint)
        self.flow_summary = self.operating_values["5 S MEAN"]
        self.flow_summary_std = self.operating_values["VARIATION σ"]
        self.flow_summary_range = self.operating_values["5 S MIN / MAX"]
        bottom.addWidget(self.operating_card, 5)
        layout.addWidget(self.overview_bottom, 4)
        self.overview_bottom.setSizePolicy(QSizePolicy.Policy.Expanding, QSizePolicy.Policy.Preferred)
        self.overview_bottom.setMinimumHeight(287)
        layout.setStretch(0, 0)
        layout.setStretch(1, 1)
        layout.setStretch(2, 0)
        self.aerodynamic_experiment = AerodynamicExperimentCard(self)
        layout.addWidget(self.aerodynamic_experiment)
        page.setWidget(self.overview_content)
        self.overview_page = page
        self.pages.addWidget(page)

    def _build_raw(self):
        page = QScrollArea()
        page.setWidgetResizable(True)
        content = QWidget()
        page.setWidget(content)
        layout = QVBoxLayout(content)
        layout.setContentsMargins(0, 0, 0, 0)
        self.raw_empty = self._empty_state(
            "USB",
            "NO SENSOR DATA",
            "ESP32-S3 not connected",
            "Connect the ESP32-S3 via Ethernet to start live pitot measurements.",
        )
        self.raw_table = self._table(("Channel", "Raw value", "Calibrated", "Unit", "Host timestamp", "Status"))
        self.raw_json = QPlainTextEdit()
        self.raw_json.setReadOnly(True)
        self.raw_json.setMaximumHeight(220)
        self.raw_table.hide()
        self.raw_json.hide()
        layout.addWidget(self.raw_empty, 1)
        self.raw_card, raw_box = self._card(layout, "Sensor telemetry", "Live ESP32-S3 / ASPD-4525 pitot telemetry")
        raw_box.addWidget(self.raw_table)
        self.raw_json_card, json_box = self._card(layout, "Complete incoming frame")
        json_box.addWidget(self.raw_json)
        self.raw_card.hide()
        self.raw_json_card.hide()
        _, box = self._card(layout, "Pitot diagnostics", "Pressure Pa: raw blue / corrected orange / filtered green")
        self.pitot_state = QLabel("NO ESP32 DIAGNOSTICS")
        self.pitot_values = QLabel()
        self.pitot_values.setWordWrap(True)
        self.pitot_chart = FlowChart()
        self.pitot_chart.series = (
            ("raw", "#2675c9", 2, False),
            ("corrected", "#c97420", 2, False),
            ("filtered", "#20804a", 2, False),
        )
        self.pitot_speed_chart = FlowChart()
        self.pitot_history = []
        self.pitot_last_seq = None
        self.pitot_last_progress = 0.0
        for widget in (
            self.pitot_state,
            self.pitot_values,
            self.pitot_chart,
            QLabel("Airspeed m/s"),
            self.pitot_speed_chart,
        ):
            box.addWidget(widget)
        self.pages.addWidget(page)

    def _build_cp(self):
        self.aerodynamic_panel = AerodynamicAnalysisPanel(self)
        self.pages.addWidget(self.aerodynamic_panel)

    def _empty_state(self, icon, title, message, detail, status=None, development=False, min_height=320):
        frame = QFrame()
        frame.setObjectName("emptyState")
        frame.setProperty("development", development)
        frame.setMinimumHeight(min_height)
        layout = QVBoxLayout(frame)
        layout.setContentsMargins(28, 28, 28, 28)
        layout.setSpacing(0)
        layout.addStretch(1)

        icon_label = QLabel(icon)
        icon_label.setObjectName("emptyStateIcon")
        icon_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        icon_label.setMinimumWidth(54)
        icon_label.setFixedHeight(54)
        layout.addWidget(icon_label, 0, Qt.AlignmentFlag.AlignHCenter)
        layout.addSpacing(16)

        title_label = QLabel(title)
        title_label.setObjectName("emptyStateTitle")
        title_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        layout.addWidget(title_label)
        layout.addSpacing(8)

        message_label = QLabel(message)
        message_label.setObjectName("emptyStateMessage")
        message_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        layout.addWidget(message_label)
        layout.addSpacing(7)

        detail_label = QLabel(detail)
        detail_label.setObjectName("emptyStateDetail")
        detail_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
        detail_label.setWordWrap(True)
        detail_label.setMaximumWidth(560)
        layout.addWidget(detail_label, 0, Qt.AlignmentFlag.AlignHCenter)
        if status:
            layout.addSpacing(18)
            status_label = QLabel(status)
            status_label.setObjectName("tagAmber")
            status_label.setAlignment(Qt.AlignmentFlag.AlignCenter)
            layout.addWidget(status_label, 0, Qt.AlignmentFlag.AlignHCenter)
        layout.addStretch(1)
        return frame

    def _table(self, headers):
        table = QTableWidget(0, len(headers))
        table.setHorizontalHeaderLabels(headers)
        table.horizontalHeader().setSectionResizeMode(QHeaderView.ResizeMode.Stretch)
        table.setAlternatingRowColors(True)
        table.setEditTriggers(QTableWidget.EditTrigger.NoEditTriggers)
        table.setSelectionBehavior(QTableWidget.SelectionBehavior.SelectRows)
        return table

    def _build_measurements(self):
        page = QWidget()
        page_layout = QVBoxLayout(page)
        page_layout.setContentsMargins(0, 0, 0, 0)
        scroll = QScrollArea()
        scroll.setWidgetResizable(True)
        scroll.setFrameShape(QFrame.Shape.NoFrame)
        scroll_content = QWidget()
        layout = QVBoxLayout(scroll_content)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(12)
        card = Card()
        box = QVBoxLayout(card)
        box.setContentsMargins(16, 14, 16, 14)
        box.setSpacing(8)
        heading = QHBoxLayout()
        heading_text = QVBoxLayout()
        heading_text.setSpacing(3)
        heading_text.addWidget(self._heading("Measurement library"))
        subtitle = QLabel("Stored locally · full CSV and JSON preserved per run")
        subtitle.setObjectName("muted")
        heading_text.addWidget(subtitle)
        heading.addLayout(heading_text)
        heading.addStretch(1)
        refresh = QPushButton("↻ Refresh")
        refresh.setObjectName("refreshButton")
        refresh.clicked.connect(self._refresh_data)
        heading.addWidget(refresh, 0, Qt.AlignmentFlag.AlignVCenter)
        box.addLayout(heading)
        self.measurements_table = self._table(("Experiment", "Timestamp", "Duration", "Avg. m/s", "Samples", "Export"))
        self.measurements_table.cellClicked.connect(self._select_run)
        self.measurements_table.hide()
        box.addWidget(self.measurements_table)
        self.measurements_empty = self._empty_state(
            "REC",
            "NO MEASUREMENTS YET",
            "No recorded datasets are available",
            "Connect the ESP32-S3 and start a measurement from the overview to create your first dataset.",
            min_height=250,
        )
        box.addWidget(self.measurements_empty)
        layout.addWidget(card)

        detail_card = Card()
        detail = QVBoxLayout(detail_card)
        detail.setContentsMargins(16, 14, 16, 14)
        detail.setSpacing(10)
        detail_heading = QHBoxLayout()
        self.measurement_detail_title = self._heading("Measurement details")
        detail_heading.addWidget(self.measurement_detail_title)
        detail_heading.addStretch(1)
        self.measurement_export_badge = QLabel("LOCAL COPY")
        self.measurement_export_badge.setObjectName("tagMuted")
        detail_heading.addWidget(self.measurement_export_badge)
        detail.addLayout(detail_heading)

        self.measurement_summary = {}
        summary = QGridLayout()
        summary.setHorizontalSpacing(18)
        summary.setVerticalSpacing(8)
        for index, (key, title) in enumerate(
            (
                ("average", "AVERAGE AIRSPEED"),
                ("duration", "DURATION"),
                ("samples", "SAMPLES"),
                ("target_rate", "TARGET RATE"),
                ("actual_rate", "ACTUAL RATE"),
            )
        ):
            cell = QWidget()
            cell_layout = QVBoxLayout(cell)
            cell_layout.setContentsMargins(0, 4, 0, 0)
            cell_layout.setSpacing(4)
            label = QLabel(title)
            label.setObjectName("measurementSummaryLabel")
            value = QLabel("—")
            value.setObjectName("measurementSummaryValue")
            cell_layout.addWidget(label)
            cell_layout.addWidget(value)
            summary.addWidget(cell, 0, index)
            self.measurement_summary[key] = value
        detail.addLayout(summary)

        preview_hint = QLabel(
            "Tables below preview the first 200 rows. Download the full CSV for every recorded sample."
        )
        preview_hint.setObjectName("hint")
        detail.addWidget(preview_hint)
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
        self.measurement_metadata = QPlainTextEdit()
        self.measurement_metadata.setReadOnly(True)
        self.measurement_metadata.setMaximumHeight(260)
        self._add_measurement_section(detail, "Experiment metadata", self.measurement_metadata)
        self.measurement_raw_preview = self._table(())
        self.measurement_raw_preview.setMaximumHeight(260)
        self._add_measurement_section(detail, "Raw pitot data · preview", self.measurement_raw_preview)
        self.measurement_processed_preview = self._table(())
        self.measurement_processed_preview.setMaximumHeight(260)
        self._add_measurement_section(detail, "Processed flow data · preview", self.measurement_processed_preview)
        development_note = QLabel("CP ANALYSIS · IN DEVELOPMENT · Pressure-tap hardware is not connected yet.")
        development_note.setObjectName("measurementDevelopment")
        detail.addWidget(development_note)
        self.measurement_detail_card = detail_card
        self.measurement_detail_card.hide()
        layout.addWidget(detail_card)
        layout.addStretch(1)
        scroll.setWidget(scroll_content)
        page_layout.addWidget(scroll)
        self.pages.addWidget(page)

    def _add_measurement_section(self, layout, title, content):
        toggle = QPushButton(title)
        toggle.setObjectName("measurementSectionToggle")
        toggle.setCheckable(True)
        content.hide()
        toggle.toggled.connect(content.setVisible)
        layout.addWidget(toggle)
        layout.addWidget(content)

    def _build_storage(self):
        page = QWidget()
        layout = QVBoxLayout(page)
        layout.setContentsMargins(0, 0, 0, 0)
        metrics = QHBoxLayout()
        self._metric(metrics, "Local free space", "", "local_space")
        self._metric(metrics, "USB storage", "", "usb_space")
        self._metric(metrics, "Awaiting export", "", "unexported")
        layout.addLayout(metrics)
        card, box = self._card(
            layout, "Export measurements", "Copy complete experiment folders to USB. Local copies are always retained."
        )
        box.addWidget(QLabel("Select measurement"))
        self.export_select = QComboBox()
        box.addWidget(self.export_select)
        buttons = QHBoxLayout()
        for label, handler in (
            ("Export selected", self._export_selected),
            ("Export all", self._export_all),
            ("Safe eject", self._eject),
            ("Reconnect simulated USB", self._reconnect_usb),
        ):
            button = QPushButton(label)
            button.clicked.connect(handler)
            buttons.addWidget(button)
            setattr(self, f"button_{handler.__name__}", button)
        box.addLayout(buttons)
        self.export_progress = QProgressBar()
        box.addWidget(self.export_progress)
        self.export_message = QLabel("Ready to export")
        box.addWidget(self.export_message)
        layout.addWidget(card)
        layout.addStretch(1)
        self.pages.addWidget(page)

    def _build_settings(self):
        page = QWidget()
        layout = QVBoxLayout(page)
        layout.setContentsMargins(0, 0, 0, 0)
        self.settings_tabs = QTabWidget()
        self.settings_tabs.setSizePolicy(QSizePolicy.Policy.Ignored, QSizePolicy.Policy.Expanding)
        self.settings_tabs.setMinimumSize(0, 0)
        general = QWidget()
        general_layout = QVBoxLayout(general)
        general_layout.setContentsMargins(0, 0, 0, 0)
        card, box = self._card(
            general_layout, "System configuration", "Live acquisition settings for the Raspberry Pi HMI."
        )
        toggle_row = QHBoxLayout()
        toggle_row.addWidget(
            QLabel("5 s flow statistics\nFlow stability, rolling mean, standard deviation and min/max.")
        )
        self.flow_toggle = QCheckBox()
        self.flow_toggle.toggled.connect(self._toggle_flow_metrics)
        toggle_row.addWidget(self.flow_toggle)
        box.addLayout(toggle_row)
        filter_row = QHBoxLayout()
        filter_row.addWidget(QLabel("ESP32 pressure low-pass filter\nCutoff frequency · 0.1–10 Hz"))
        self.filter_cutoff = QDoubleSpinBox()
        self.filter_cutoff.setRange(0.1, 10.0)
        self.filter_cutoff.setSingleStep(0.1)
        self.filter_cutoff.setDecimals(1)
        self.filter_cutoff.setSuffix(" Hz")
        self.filter_cutoff.setValue(1.0)
        filter_row.addWidget(self.filter_cutoff)
        self.filter_apply = QPushButton("Apply to ESP32")
        self.filter_apply.clicked.connect(self._apply_filter_cutoff)
        filter_row.addWidget(self.filter_apply)
        box.addLayout(filter_row)
        self.filter_status = QLabel("Filter setting will be sent when the ESP32 connects.")
        self.filter_status.setObjectName("hint")
        box.addWidget(self.filter_status)
        graph_row = QHBoxLayout()
        graph_caption = QLabel(
            "Graph Y-axis maximum · m/s\nDisplay scale only — does not change the 40 m/s AUTO limit."
        )
        graph_caption.setWordWrap(True)
        graph_row.addWidget(graph_caption, 1)
        self.graph_max_spin = QDoubleSpinBox()
        self.graph_max_spin.setRange(40.0, 120.0)
        self.graph_max_spin.setSingleStep(5.0)
        self.graph_max_spin.setDecimals(1)
        self.graph_max_spin.setSuffix(" m/s")
        self.graph_max_spin.setValue(50.0)
        graph_row.addWidget(self.graph_max_spin)
        self.graph_apply = QPushButton("Save graph scale")
        self.graph_apply.clicked.connect(self._apply_graph_airspeed)
        graph_row.addWidget(self.graph_apply)
        box.addLayout(graph_row)
        self.graph_limit_status = QLabel("The graph can display airspeeds above the controller limit.")
        self.graph_limit_status.setObjectName("hint")
        self.graph_limit_status.setWordWrap(True)
        box.addWidget(self.graph_limit_status)
        self.settings_grid = QGridLayout()
        box.addLayout(self.settings_grid)
        box.addWidget(self._heading("Pressure-tap system"))
        box.addWidget(QLabel("IN DEVELOPMENT · Multi-point Cp hardware is not connected yet."))
        box.addWidget(
            QLabel(
                "Current hardware: ESP32-S3 + ASPD-4525 differential pressure sensor over Ethernet TCP. Fan/VFD control and angle-of-attack sensing remain disabled until commissioned."
            )
        )
        general_layout.addWidget(card)
        general_layout.addStretch(1)
        self.settings_tabs.addTab(general, "General")
        self.calibration_panel = CalibrationPanel(self)
        self.settings_tabs.addTab(self.calibration_panel, "Calibration")
        self.settings_tabs.currentChanged.connect(
            lambda index: self.calibration_panel.refresh_runs() if index == 1 else None
        )
        layout.addWidget(self.settings_tabs)
        self.pages.addWidget(page)

    def _apply_style(self):
        # Paint native tab/scroll surfaces explicitly, including Settings tabs.
        # Windows dark mode can otherwise supply their viewport background.
        for tabs in self.findChildren(QTabWidget):
            for index in range(tabs.count()):
                tab = tabs.widget(index)
                surfaces = [tab]
                scrolls = tab.findChildren(QScrollArea)
                if isinstance(tab, QScrollArea):
                    scrolls.append(tab)
                for scroll in scrolls:
                    surfaces.extend([scroll.viewport(), scroll.widget()])
                for surface in surfaces:
                    if surface is not None:
                        surface.setProperty('workspaceSurface', True)
                        surface.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)
                        surface.setAutoFillBackground(True)
        self.setStyleSheet(f"""
            QWidget {{ color:{INK}; font-family:Arial; font-size:14px; }}
            QMainWindow, #center {{ background:{CREAM}; }}
            #workspaceSplitter::handle {{ background:#bfc2c5; }}
            #workspaceSplitter::handle:hover {{ background:{RED}; }}
            #verticalResizeHandle {{ background:#5c6065; border-top:2px solid #92969a; border-radius:3px; }}
            #verticalResizeHandle:hover {{ background:{RED}; }}
            #overviewScroll, #overviewContent, #overviewScroll > QWidget {{ background:{CREAM}; }}
            #navigation {{ background:{RED}; color:white; }}
            #navigation QLabel {{ color:white; }}
            #brandLogo {{ font-size:17px; font-weight:800; padding:4px 7px; }}
            #brand {{ font-size:12px; font-weight:800; letter-spacing:1px; padding:4px 7px 18px; border-bottom:1px solid rgba(255,255,255,.35); }}
            #navSection {{ color:rgba(255,255,255,.82); font-size:9px; letter-spacing:1.5px; padding:8px 10px; }}
            QPushButton {{ background:white; color:{INK}; border:1px solid #c8c8c4; border-radius:4px; padding:8px 12px; font-weight:600; }}
            QPushButton:hover {{ background:#f1f1ee; border-color:#adada8; }}
            QPushButton:disabled {{ color:#999; }}
            #navigation QPushButton {{ background:transparent; color:rgba(255,255,255,.86); border:0; border-radius:4px; text-align:left; padding:11px 10px; font-weight:600; }}
            #navigation QPushButton:hover {{ background:rgba(255,255,255,.11); }}
            #navigation QPushButton:checked {{ background:white; color:{RED}; font-weight:700; }}
            #navigation QPushButton {{ text-align:left; }}
            #exitButton {{ background:rgba(255,255,255,.06); border:1px solid rgba(255,255,255,.22); border-radius:4px; text-align:left; padding:10px 11px; font-weight:700; }}
            #exitButton:hover {{ background:white; color:#202225; }}
            #hardwareModeBadge {{ background:#e6f3ed; color:#16865f; border:1px solid #badbca; border-radius:3px; padding:4px 6px; font-size:8px; font-weight:800; }}
            #facilityLabel {{ color:rgba(255,255,255,.86); font-size:11px; }}
            #primaryButton {{ background:{RED}; border-color:{RED}; color:white; font-weight:700; }}
            #primaryButton:hover {{ background:#9f2018; border-color:#9f2018; }}
            #primaryButton[compact="true"], #recordStopButton {{ padding:9px 13px; font-size:11px; }}
            #primaryButton[compact="true"] {{ min-width:137px; max-width:137px; }}
            #recordStopButton {{ min-width:101px; max-width:101px; }}
            #header {{ background:white; border-bottom:1px solid {LINE}; min-height:50px; max-height:50px; }}
            #header QLabel {{ color:#777; font-size:9px; letter-spacing:1px; }}
            #pageTitle {{ font-size:25px; font-weight:700; }}
            #eyebrow {{ color:{RED}; font-size:9px; font-weight:800; letter-spacing:1.5px; }}
            #muted {{ color:{MUTED}; font-size:11px; }}
            #hint {{ color:#84847f; font-size:10px; }}
            #footer {{ color:#8a8a85; font-size:8px; letter-spacing:1px; padding-top:5px; }}
            #card {{ background:white; border:1px solid {LINE}; border-radius:6px; }}
            #card[accent="true"] {{ border-color:#d4c0bd; border-left:4px solid {RED}; }}
            #chartCard {{ background:white; border:1px solid {LINE}; border-top:3px solid {RED}; border-radius:6px; }}
            #cardHeading {{ font-size:15px; font-weight:700; }}
            #smallLabel {{ color:#727272; font-size:8px; font-weight:800; letter-spacing:1px; }}
            #operatingValue {{ font-size:14px; font-weight:700; }}
            #operatingCell {{ border-top:1px solid #e9e8e4; }}
            #metricValue, #metricValueRed {{ font-size:34px; font-weight:700; }}
            #metricValueRed {{ color:{RED}; }}
            #metricUnit {{ color:#777; font-size:13px; font-weight:500; }}
            #tagAmber, #tagMuted {{ padding:4px 7px; border:1px solid #ead0a2; border-radius:3px; background:#fff1d8; color:#975900; font-size:8px; font-weight:800; }}
            #tagMuted {{ background:#efefec; border-color:#d7d7d2; color:#6f6f6c; }}
            #tagSuccess {{ padding:4px 7px; border:1px solid #badbca; border-radius:3px; background:#e6f3ed; color:#16865f; font-size:8px; font-weight:800; }}
            #rightSidebar {{ background:{PANEL}; color:#f5f5f5; border-left:1px solid #303236; }}
            #rightSidebar QLabel {{ color:#eee; }}
            #rightSidebar QCheckBox {{ color:#eee; }}
            #rightSidebarScroll {{ background:{PANEL}; border:0; }}
            #rightSidebar #card[section="true"] {{ background:transparent; border:0; border-top:1px solid #3a3d42; border-radius:0; }}
            #rightSidebar #cardHeading {{ color:white; font-size:12px; }}
            #rightSidebar #smallLabel {{ color:#bbb; }}
            #rightSidebar #eyebrow {{ color:#ff776e; }}
            #rightSidebar #sidebarTitle {{ color:white; font-size:18px; }}
            #rightSidebar #tagAmber {{ background:#fff1d8; border-color:#ead0a2; color:#975900; }}
            #rightSidebar #tagError {{ background:#b12322; border:1px solid #df6661; border-radius:3px; color:white; padding:4px 7px; font-size:9px; font-weight:800; }}
            #rightSidebar #tagSuccess {{ background:#e6f3ed; border-color:#badbca; color:#16865f; }}
            #rightSidebar #stopButton {{ border:1px solid #d36c67; color:#a82020; font-weight:800; }}
            #rightSidebar #hardwareBadge {{ background:#e6f3ed; border:1px solid #badbca; border-radius:3px; color:#16865f; padding:3px 6px; font-size:8px; font-weight:800; }}
            #rightSidebar #healthLabel {{ color:#bdc0c4; font-size:10px; }}
            #rightSidebar #healthValue {{ color:#bdc0c4; font-size:9px; font-weight:700; }}
            #rightSidebar #diagnosticsPanel {{ background:white; border:1px solid #c9c9c5; border-radius:5px; }}
            #rightSidebar #reynoldsValue {{ color:#eee; font-size:11px; font-weight:600; }}
            #rightSidebar #diagnosticsSummary {{ color:#62666b; font-size:10px; }}
            #diagnosticsTree {{ background:white; alternate-background-color:#fafafa; color:{INK}; border:0; font-size:11px; }}
            #diagnosticsTree::item {{ padding:4px 2px; }}
            #diagnosticsTree::item:selected {{ background:#fce4df; color:{INK}; }}
            #hardwareBadge {{ background:#e6f3ed; border:1px solid #badbca; border-radius:3px; color:#16865f; padding:3px 6px; font-size:8px; font-weight:800; }}
            #sideValue {{ font-size:19px; font-weight:700; }}
            #development {{ background:#292c30; border:1px solid #444; border-radius:4px; }}
            #rightSidebar #developmentText {{ color:#ffd58a; background:transparent; border:0; padding:0; font-size:11px; font-weight:700; }}
            #rightSidebar #hint {{ color:#abb0b6; font-size:10px; }}
            #rightSidebar #controlHelp {{ color:#bbc3cb; font-size:10px; line-height:1.2; }}
            #rightSidebar #controlLockReason {{ color:#e6bc77; background:#393124; border:1px solid #665337; border-radius:5px; padding:8px; font-size:10px; }}
            #rightSidebar #development QComboBox {{ background:white; color:#17212b; border:1px solid #cbd1d7; border-radius:5px; padding:3px 9px; min-height:30px; font-size:13px; }}
            #rightSidebar #development QComboBox:focus {{ border:2px solid {RED}; }}
            #rightSidebar #development QLineEdit#operatorNumericInput {{ background:white; color:#17212b; border:1px solid #cbd1d7; border-radius:5px; padding:7px 9px; min-height:26px; font-size:14px; }}
            #rightSidebar #development QLineEdit#operatorNumericInput:focus {{ border:2px solid {RED}; }}
            #rightSidebar #development QPushButton {{ padding:9px 10px; min-height:22px; border-radius:5px; font-weight:600; }}
            #rightSidebar #development QPushButton:disabled {{ background:#3b4147; border:1px solid #535961; color:#949da6; }}
            #rightSidebar #development QPushButton:enabled {{ background:white; color:#21262e; }}
            #rightSidebar #development QPushButton:hover:enabled {{ background:#fff0ed; border-color:{RED}; }}
            #safetyNote {{ color:#92969a; font-size:9px; }}
            #developmentText {{ color:#9a6100; background:#fff4dd; border:1px solid #ead0a2; border-radius:4px; padding:4px 6px; font-size:9px; font-weight:700; }}
            #warningNotice {{ background:#3a3022; border:1px solid #5b482c; border-radius:4px; }}
            #rightSidebar #warningText {{ color:#ffd695; font-size:10px; }}
            #rightSidebar #sidebarHint {{ color:#7f858c; font-size:9px; }}
            #eventScroll, #eventList {{ background:transparent; border:0; }}
            #eventEntry {{ background:transparent; border:0; border-left:2px solid #5c6065; }}
            #rightSidebar #eventTime {{ color:#7f858c; font-size:9px; }}
            #rightSidebar #eventMessage {{ color:#c6c8cb; font-size:10px; }}
            #actualLegendLine {{ background:{RED}; }}
            #meanLegendLine {{ background:#2f3338; }}
            #chartCard #cardHeading {{ font-size:16px; }}
            #chartCard #muted {{ font-size:11px; }}
            #chartLegendText {{ color:#656565; font-size:10px; }}
            #chartFooter {{ border-top:1px solid #e9e8e4; }}
            #chartFooterLabel {{ color:#858580; font-size:8px; letter-spacing:1px; }}
            #chartFooterValue {{ color:#4d4d4b; font-size:9px; font-weight:700; padding-left:6px; }}
            #chartFooter #hint {{ font-size:8px; }}
            #formLabel {{ color:#5d5d5d; font-size:12px; margin-top:12px; }}
            #measurementName {{ padding:10px 11px; }}
            #recordingHint {{ color:#84847f; font-size:9px; }}
            #recordStatLabel {{ color:#878783; font-size:8px; font-weight:700; letter-spacing:1px; }}
            #recordStatValue {{ color:{INK}; font-size:20px; font-weight:700; }}
            #refreshButton {{ padding:7px 11px; }}
            #measurementSummaryLabel {{ color:#878783; font-size:8px; font-weight:700; letter-spacing:1px; }}
            #measurementSummaryValue {{ color:{INK}; font-size:18px; font-weight:700; }}
            #measurementSectionToggle {{ text-align:left; background:#f5f5f2; border-color:{LINE}; }}
            #measurementDevelopment {{ color:#975900; background:#fff1d8; border:1px solid #ead0a2; border-radius:4px; padding:8px 10px; font-size:9px; font-weight:700; }}
            #emptyState {{ background:white; border:1px dashed #cfcfca; border-radius:6px; color:{INK}; }}
            #emptyState[development="true"] {{ border-left:4px solid #c58a1b; }}
            #emptyStateIcon {{ min-width:54px; max-width:120px; background:#fff7f5; border:1px solid #d5b7b2; border-radius:6px; color:{RED}; padding:0 10px; font-size:13px; font-weight:850; letter-spacing:1px; }}
            #emptyStateTitle {{ color:{INK}; font-size:18px; font-weight:700; letter-spacing:1.25px; }}
            #emptyStateMessage {{ color:#575754; font-size:14px; }}
            #emptyStateDetail {{ color:#8a8a85; font-size:11px; }}
            QLineEdit, QComboBox, QPlainTextEdit, QTableWidget {{ background:white; color:{INK}; border:1px solid #c9c9c5; border-radius:4px; padding:7px; }}
            QLineEdit:focus, QComboBox:focus {{ border-color:{RED}; }}
            QHeaderView::section {{ background:#f1f1ee; color:#555; border:0; padding:7px; font-weight:700; }}
            QTableWidget {{ gridline-color:#e9e8e4; }}
            QTabWidget::pane {{ border:1px solid #deded9; background:{CREAM}; }}
            QWidget[workspaceSurface="true"] {{ background:{CREAM}; color:{INK}; }}
            #aerodynamicPanel QWidget[aerodynamicSurface="true"], #aerodynamicScroll {{ background:{CREAM}; color:{INK}; }}
            #aerodynamicPanel QCheckBox {{ color:{INK}; background:transparent; }}
            QTabBar::tab {{ background:#eee; padding:10px 22px; color:{INK}; }}
            QTabBar::tab:selected {{ background:white; color:{RED}; border-bottom:2px solid {RED}; }}
            #calibrationCard {{ background:white; border:1px solid #deded9; border-radius:5px; }}
            #calibrationHeading {{ font-size:17px; font-weight:700; }}
            #calibrationSource {{ color:{INK}; font-weight:600; }}
            QProgressBar {{ background:#eee; border:0; height:10px; text-align:center; }}
            QProgressBar::chunk {{ background:{RED}; }}
        """)

    def _show_page(self, key):
        keys = [item[0] for item in PAGES]
        self.page_key = key
        self.pages.setCurrentIndex(keys.index(key))
        # Recalculate geometry for the selected page, not the tallest hidden page.
        self.pages.updateGeometry()
        page = PAGES[keys.index(key)]
        self.page_title.setText(page[3])
        self.page_description.setText(page[4])
        self.section_number.setText(f"FLIGHT DECK / {keys.index(key) + 1:02}")
        for name, button in self.nav_buttons.items():
            button.setChecked(name == key)
        if key in ("measurements", "storage"):
            self._refresh_data()
        if key == 'cp':
            self.aerodynamic_panel.refresh()
        if key == "settings" and self.settings_tabs.currentIndex() == 1:
            self.calibration_panel.refresh_status()

    def _request(self, path, body=None, callback=None):
        request = QNetworkRequest(QUrl("http://127.0.0.1:8000/api/" + path))
        if body is None:
            reply = self.network.get(request)
        else:
            request.setHeader(QNetworkRequest.KnownHeaders.ContentTypeHeader, "application/json")
            reply = self.network.post(request, json.dumps(body).encode("utf-8"))

        def finished():
            raw = bytes(reply.readAll())
            try:
                data = json.loads(raw.decode("utf-8")) if raw else {}
            except (UnicodeDecodeError, json.JSONDecodeError):
                data = {}
            status = reply.attribute(QNetworkRequest.Attribute.HttpStatusCodeAttribute)
            error = None
            if reply.error() != QNetworkReply.NetworkError.NoError:
                detail = data.get("detail") if isinstance(data, dict) else None
                error = str(detail or reply.errorString())
            elif status and int(status) >= 400:
                error = str(data.get("detail", "Request failed"))
            reply.deleteLater()
            if callback:
                callback(data, error)

        reply.finished.connect(finished)

    def _get(self, path, callback):
        self._request(path, callback=callback)

    def _post(self, path, body=None, callback=None):
        self._request(path, body={} if body is None else body, callback=callback)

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
        self.filter_cutoff.setValue(data.get("filter_cutoff_hz", 1.0))
        self.flow_toggle.blockSignals(True)
        self.flow_toggle.setChecked(data.get("flow_metrics_enabled", True))
        self.flow_toggle.blockSignals(False)
        names = (
            ("simulation", "Simulation mode"),
            ("sample_rate_hz", "Expected pitot rate · Hz"),
            ("air_density", "Air density · kg/m³"),
            ("max_airspeed_ms", "AUTO setpoint limit · m/s"),
            ("esp32_host", "ESP32 Ethernet host"),
            ("esp32_port", "ESP32 TCP port"),
            ("data_directory", "Local data directory"),
            ("usb_mount_path", "USB mount path"),
            ("simulate_usb", "Simulated USB export"),
        )
        for index, (key, label) in enumerate(names):
            existing_name = self.settings_grid.itemAtPosition(index, 0)
            if existing_name is None:
                self.settings_grid.addWidget(QLabel(label), index, 0)
            existing_value = self.settings_grid.itemAtPosition(index, 1)
            if existing_value is None:
                self.settings_grid.addWidget(QLabel(str(data.get(key, ""))), index, 1)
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

    def _set_signal_indicator(self, label, color, blink=False, detail=""):
        """Non-safety indication; based solely on fresh status telemetry."""
        self._indicator_colors = None
        signature = (label, color, blink, detail)
        if signature != (self._indicator_label, self._indicator_color, self._indicator_blink, self._indicator_detail):
            self._indicator_epoch = time.monotonic()
        self._indicator_label = label
        self._indicator_color = color
        self._indicator_blink = blink
        self._indicator_detail = detail
        self.status_label.setText(label)
        self.status_label.setToolTip(detail)
        self.status_lamp.setToolTip(detail)
        self._tick_indicator()

    def _tick_indicator(self):
        """100% local Qt animation; no hardware outputs or motor commands."""
        if self._last_status_ok and time.monotonic() - self._last_status_ok > 2.0:
            self._last_status_ok = 0.0
            self.reynolds_widget.unavailable("HMI status feed stale; fresh temperature telemetry required.")
            self._set_signal_indicator("UNKNOWN", "#808080", False, "HMI status feed stale; fan may still rotate")
        elapsed = time.monotonic() - self._indicator_epoch
        lit = not self._indicator_blink or (elapsed % 1.0) < 0.5
        color = self._indicator_color if lit else "#b0b0ad"
        colors = getattr(self, '_indicator_colors', None)
        if colors is None:
            self.status_lamp.setText("●")
            self.status_lamp.setStyleSheet(f"color: {color}; font-size: 27px; font-weight: 900;")
        else:
            self.status_lamp.setText(' '.join(f'<span style="color:{c}">●</span>' for c in colors))
            self.status_lamp.setStyleSheet("font-size: 18px; font-weight: 900;")
        self.status_label.setStyleSheet("font-size: 10px; font-weight: 800; letter-spacing: 0.4px;")

    def _update_signal_from_status(self, drive, is_sim, stale, state, fault, pressed):
        if is_sim:
            self._set_signal_indicator(
                "SIMULATION", "#808080", False, "Simulated data; hardware status is not verified"
            )
        elif stale:
            self._set_signal_indicator("UNKNOWN", "#808080", False, "ESP32 disconnected/stale; fan may still rotate")
        else:
            indication = status_indication(drive)
            if not indication['available']:
                self._set_signal_indicator("UNKNOWN", "#808080", False, indication['text'])
                return
            # Retain existing operator labels; all three colors come from ESP32.
            label = (
                "E-STOP"
                if pressed
                else "RESET REQUIRED"
                if fault == "EMERGENCY_STOP"
                else "FAULT"
                if state == "FAULT" or fault not in ("NONE", None)
                else "RESET REQUIRED"
                if drive.get("reset_required") in (1, True) and state != "INIT"
                else state
            )
            self._set_signal_indicator(label, "#808080", False, indication['text'])
            self._indicator_colors = tuple(
                color if indication[key] else "#b0b0ad"
                for key, color in [('green', '#20a65a'), ('yellow', '#d99923'), ('red', '#d33226')]
            )
            self._tick_indicator()

    def _set_machine_badge(self, value, style):
        if self.tunnel_badge.text() != value or self.tunnel_badge.objectName() != style:
            self.tunnel_badge.setText(value)
            self.tunnel_badge.setObjectName(style)
            self.tunnel_badge.style().unpolish(self.tunnel_badge)
            self.tunnel_badge.style().polish(self.tunnel_badge)

    def _selected_mode(self):
        # Reynolds is an HMI input representation, never an ESP32 mode.
        return "MANUAL" if self.mode_select.currentText() == "MANUAL" else "AUTO"

    def _on_mode_selection_changed(self, selected):
        # Update the visible input immediately, even when no ESP32 is connected.
        self._mode_draft = True
        self.mode_value_stack.setCurrentIndex(self.mode_select.currentIndex())
        self._refresh_mode_controls()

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
        self.mode_value_stack.setCurrentIndex(self.mode_select.currentIndex())
        # Input values remain editable for offline layout previews.
        self.setpoint_spin.setEnabled(True)
        self.manual_hz.setEnabled(True)
        self.mode_select.setEnabled(True)
        self.mode_apply.setEnabled(online and can_select_mode(drive, selected))
        # Applying an operating point requires physical READY.
        self.setpoint_apply.setEnabled(
            ready
            and selected == active_mode == "AUTO"
            and self.mode_select.currentIndex() != 2
            and self.setpoint_spin.has_valid_value()
        )
        self.manual_apply.setEnabled(ready and selected == active_mode == "MANUAL" and self.manual_hz.has_valid_value())
        self.reynolds_widget.refresh(self.state, self.config.get("max_airspeed_ms", 40.0))
        if not self._last_status_ok or time.monotonic() - self._last_status_ok > 2.0:
            self.reynolds_widget.unavailable("HMI status feed unavailable; fresh temperature telemetry required.")
        self.reynolds_widget.apply_button.setEnabled(
            ready
            and selected == active_mode == "AUTO"
            and self.mode_select.currentIndex() == 2
            and self.reynolds_widget.preview is not None
            and not (self.state.get("calibration") or {}).get("active", False)
        )
        self.operating_values["REYNOLDS NUMBER"].setText(self.reynolds_widget.values["actual"].text())
        active_input = self.setpoint_spin if selected == "AUTO" else self.manual_hz
        if self.mode_select.currentIndex() == 2:
            self.input_validation.setText("")
        elif not active_input.has_valid_value():
            self.input_validation.setText(
                f"Invalid value. Enter {getattr(active_input, 'minimum_value', 0):g}–{active_input.maximum():g} "
                + ("m/s." if selected == "AUTO" else "Hz.")
            )
        else:
            self.input_validation.setText("")
        if not online:
            reason = "OFFLINE · Values can be entered, but applying requires a connected ESP32 in READY."
        elif not ready and can_select_mode(drive, selected):
            reason = "Pitot unavailable. Apply MANUAL mode to continue the physical start procedure."
        elif not ready:
            reason = "LOCKED · Apply is only permitted when the physical machine is in READY."
        elif selected != active_mode:
            reason = f"Selected {selected}; ESP32 is still in {active_mode}. Click Apply mode first."
        elif self.mode_select.currentIndex() == 2:
            reason = "AUTO active · Review calculated airspeed, then Apply Reynolds Setpoint."
        elif selected == "AUTO":
            reason = "AUTO active · Enter airspeed in m/s, then Apply setpoint."
        else:
            reason = "MANUAL active · Enter V20 frequency in Hz, then Apply frequency."
        self.control_lock_reason.setText(reason)

    def _apply_setpoint(self):
        if (self.state.get("esp32") or {}).get("state") != "READY":
            self._show_error("Apply setpoint requires physical READY.")
            return
        if self.mode_select.currentText() != "AUTO" or (self.state.get("esp32") or {}).get("mode") != "AUTO":
            self._show_error("Apply AUTO mode before entering an airspeed setpoint.")
            return
        if self.state.get("simulation") or (self.state.get("esp32") or {}).get("stale", True):
            self._show_error("ESP32 telemetry is not available.")
            return
        try:
            target = self.setpoint_spin.value()
        except ValueError as exc:
            self._show_error(str(exc))
            return
        self.setpoint_apply.setEnabled(False)

        def done(data, error):
            if error:
                self._show_error(f"ESP32 setpoint rejected: {error}")
            self._on_status(data, None) if not error else None

        self._post("tunnel/setpoint", {"airspeed_ms": target}, done)

    def _apply_reynolds(self):
        self._refresh_mode_controls()
        if not self.reynolds_widget.apply_button.isEnabled():
            self._show_error(self.reynolds_widget.error or "Reynolds Apply requires fresh AUTO/READY telemetry.")
            return
        payload = dict(self.reynolds_widget.preview)
        self.reynolds_widget.apply_button.setEnabled(False)
        self._post(
            "tunnel/setpoint",
            payload,
            lambda data, error: self._show_error(str(error)) if error else self._on_status(data, None),
        )

    def _apply_mode(self):
        if not self.mode_apply.isEnabled():
            self._show_error('Mode selection unavailable in the current state')
            return
        self._post(
            'tunnel/mode',
            {'mode': self._selected_mode()},
            lambda data, error: self._show_error(str(error)) if error else self._on_status(data, None),
        )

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
        self._post(
            'tunnel/frequency',
            {'hz': frequency},
            lambda data, error: self._show_error(str(error)) if error else self._on_status(data, None),
        )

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
                self._set_signal_indicator("UNKNOWN", "#808080", False, "HMI backend unreachable; fan may still rotate")
                self.connection.setText("RECONNECTING")
                self.connection.setObjectName("tagAmber")
                self.connection.style().unpolish(self.connection)
                self.connection.style().polish(self.connection)
                return
            self.connection.setText("● HMI ONLINE")
            self.connection.setObjectName("tagSuccess")
            self.connection.style().unpolish(self.connection)
            self.connection.style().polish(self.connection)
            self._on_status(data, None)

        self._get("status", done)

    def _on_status(self, data, error):
        if error:
            self._last_status_ok = 0.0
            self.reynolds_widget.unavailable("HMI status feed stale; fresh temperature telemetry required.")
            self._set_signal_indicator("UNKNOWN", "#808080", False, "HMI status request failed; fan may still rotate")
            return
        self._last_status_ok = time.monotonic()
        self.state = data
        if self.page_key == "settings" and self.settings_tabs.currentIndex() == 1:
            self.calibration_panel.render(data.get("calibration") or {})
        filter_status = data.get("pressure_filter", {})
        if self.page_key == "settings":
            configured = filter_status.get("configured_cutoff_hz", self.config.get("filter_cutoff_hz", 1.0))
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
        drive = data.get("esp32") or {}
        is_sim = bool(data.get("simulation"))
        stale = bool(drive.get("stale", True)) if not is_sim else False
        machine_state = data.get("tunnel_state", "UNKNOWN") if is_sim else drive.get("state", "UNKNOWN")
        machine_fault = "NONE" if is_sim else drive.get("fault", "UNKNOWN")
        estop_pressed = drive.get("estop_pressed") == 1
        waiting_for, _ = wait_diagnostics(drive)
        waiting = not stale and not is_sim and machine_state in {"INIT", "WAIT"}
        self.waiting_for_heading.setVisible(waiting)
        self.waiting_for_text.setVisible(waiting)
        self.waiting_for_text.setText(
            "\n".join(f"- {reason}" for reason in waiting_for) if waiting_for else "No blocking conditions reported."
        )
        self.diagnostics_text.update_status(drive, stale=stale, simulation=is_sim, system=data.get("system"))
        self._update_signal_from_status(drive, is_sim, stale, machine_state, machine_fault, estop_pressed)
        if stale:
            self._set_machine_badge("UNKNOWN", "tagError")
            self.tunnel_state_detail.setText("ESP32 status UNKNOWN. Fan may still rotate.")
        elif machine_fault == "EMERGENCY_STOP":
            self._set_machine_badge("E-STOP", "tagError")
            self.tunnel_state_detail.setText(
                "E-stop PRESSED; fan may coast."
                if estop_pressed
                else "E-stop released; physical RESET required. Fan may still rotate."
            )
        elif machine_state == "FAULT" or machine_fault not in ("NONE", None):
            self._set_machine_badge("FAULT", "tagError")
            self.tunnel_state_detail.setText(f"Fault: {machine_fault}. Physical RESET required.")
        else:
            self._set_machine_badge(
                machine_state, "tagSuccess" if machine_state in ("READY", "RUNNING") else "tagAmber"
            )
            self.tunnel_state_detail.setText(f"State: {machine_state} · physical START/RESET only")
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
        self.vfd_status_text.setText(
            "VFD: no current status"
            if stale
            else f"Mode {drive.get('mode', 'UNKNOWN')} · Requested {self._fixed(drive.get('manual_hz'), 2)} Hz"
            f" · Ramped {self._fixed(drive.get('applied_hz'), 2)} Hz"
            f" · Actual VFD {self._fixed(drive.get('actual_hz') if drive.get('motor_ok') else None, 2)} Hz"
            f" · Pitot {self._fixed(drive.get('pv') if drive.get('sensor_ok') else None, 2)} m/s"
            f" · AUTO target {self._fixed(drive.get('sp'), 2)} m/s"
            f" · Relay {drive.get('safety_relay_ok', 'UNKNOWN')} · Reset required {drive.get('reset_required', 'UNKNOWN')}"
            f" · Pi/ESP32 {drive.get('pi_connected', 'UNKNOWN')}"
            f" · motor_ok={int(bool(drive.get('motor_ok')))}"
            f" · sensor_ok={int(bool(drive.get('sensor_ok')))}"
        )
        self.timing_status_text.setText(
            "Control cycle: awaiting telemetry"
            if stale
            else f"Control: {self._fixed(drive.get('control_hz'), 1)} Hz"
            f" · execution {drive.get('execution_us', '—')} µs"
            f" · overruns {drive.get('overruns', '—')}"
            f" · missed {drive.get('missed_deadlines', '—')}"
        )
        self._render_pitot(data)
        sample = data.get("sample") or {}
        measurement = data.get("measurement") or {}
        live = bool(data.get("sensor_fresh"))
        connection_status = (data.get("system") or {}).get("connection")
        self.hardware_mode_badge.setText(
            "ESP32 ONLINE"
            if connection_status == "ONLINE"
            else "ESP32 OFFLINE"
            if connection_status == "OFFLINE"
            else "ESP32 ETHERNET"
        )
        self.mode_tag.setText("● LIVE HARDWARE" if live else "WAITING FOR ESP32")
        enabled = self.config.get("flow_metrics_enabled", True)
        self.stability_unit.setVisible(enabled)
        stability = sample.get("flow_stability_pct") if enabled else None
        speed = sample.get("airspeed_ms")
        sample_timestamp = sample.get("host_timestamp")
        if sample_timestamp:
            self.airspeed.setText(self._fixed(speed, 2))
            self.dynamic.setText(self._fixed(sample.get("dynamic_pressure_pa"), 1))
            self.temperature.setText(self._fixed(sample.get("temperature_c"), 1))
            self.stability.setText(self._fixed(stability, 1) if enabled else "OFF")
        self.airspeed_note.setText("Pitot-derived velocity")
        self.dynamic_note.setText("q∞ · differential pressure")
        self.temperature_note.setText("Test section ambient")
        self.stability_note.setText("5 s rolling window · flow > 1 m/s" if enabled else "Disabled in Settings")
        if speed is not None and sample_timestamp != self.last_sample_timestamp:
            self.last_sample_timestamp = sample_timestamp
            now = time.monotonic()
            self.history.append({"t": now, "speed": speed, "mean": sample.get("flow_mean_ms")})
            self.history = [item for item in self.history if now - item["t"] <= 60]
            self.chart.set_points(self.history, self.config.get("graph_max_airspeed_ms", 50))
            self.side_speed.setText(f"{self._fixed(speed)} m/s")
            self.side_stability.setText(f"{self._fixed(stability, 1)} %" if enabled else "OFF")
            self.flow_summary.setText(f"{self._fixed(sample.get('flow_mean_ms'))} m/s")
            self.flow_summary_std.setText(f"{self._fixed(sample.get('flow_std_ms'), 3)} m/s")
            self.flow_summary_range.setText(
                f"{self._fixed(sample.get('flow_min_ms'))} / {self._fixed(sample.get('flow_max_ms'))} m/s"
            )
            self.stream_note.setText(
                f"LIVE SENSOR · {self._fixed(data.get('sample_age_s'), 1)} s sample age"
                if live
                else "Waiting for telemetry"
            )
        self.measurement_badge.setText(measurement.get("state", "IDLE"))
        self.elapsed.setText(self._duration(measurement.get("elapsed_s", 0)))
        self.samples.setText(f"{measurement.get('samples', 0):,}")
        requested_rate = measurement.get("recording_rate_hz")
        actual_rate = measurement.get("actual_sample_rate_hz", 0.0)
        self.sample_rate.setText(
            f"{actual_rate:.1f} Hz"
            if actual_rate
            else f"Target {requested_rate or self.recording_rate_spin.value()} Hz"
        )
        recording = measurement.get("state") == "RECORDING"
        self.recording_rate_spin.setEnabled(not recording)
        if recording:
            self.measurement_name.setText(measurement.get("name", ""))
        self.measurement_name.setEnabled(not recording)
        valid_name = bool(re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9 _.-]{0,79}", self.measurement_name.text().strip()))
        self.record_start.setEnabled(live and not recording and valid_name)
        self.record_stop.setEnabled(recording)
        self.file_status.setText(
            measurement.get("error")
            or (
                f"{measurement.get('file_status')} · {measurement.get('name')}"
                if measurement.get("name")
                else ("Ready · enter a measurement name" if live else "Connect ESP32-S3 via Ethernet to record.")
            )
        )
        for key, label in self.health_labels.items():
            value = str((data.get("system") or {}).get(key, "—"))
            label.setText(value)
            label.setToolTip(self.usb_health.text() if key == "storage" else value)
            if label.property("healthState") != value:
                color = (
                    "#ef9a9a"
                    if value.upper() in {"OFFLINE", "DISCONNECTED", "ERROR", "FAIL"}
                    else "#e6bc77"
                    if value.upper() in {"UNKNOWN", "UNAVAILABLE", "NO DATA", "NOT COMMISSIONED"}
                    else "#69caa4"
                    if value.upper() in {"OK", "ONLINE", "CONNECTED", "LOCAL"}
                    else "#bdc0c4"
                )
                label.setStyleSheet(f"color:{color}; font-size:9px; font-weight:700;")
                label.setProperty("healthState", value)
        self.warnings.setText(" · ".join(data.get("errors", []) + data.get("warnings", [])) or "No warnings")
        events = data.get("events", [])[:8]
        signature = json.dumps(events, sort_keys=True)
        if signature != self.last_events:
            self.last_events = signature
            while self.event_list_layout.count():
                item = self.event_list_layout.takeAt(0)
                widget = item.widget()
                if widget:
                    widget.deleteLater()
            for event in events:
                entry = QFrame()
                entry.setObjectName("eventEntry")
                entry_layout = QVBoxLayout(entry)
                entry_layout.setContentsMargins(9, 0, 0, 12)
                entry_layout.setSpacing(2)
                timestamp = QLabel(self._time(event.get("timestamp")))
                timestamp.setObjectName("eventTime")
                message = QLabel(event.get("message", ""))
                message.setObjectName("eventMessage")
                message.setWordWrap(True)
                entry_layout.addWidget(timestamp)
                entry_layout.addWidget(message)
                self.event_list_layout.addWidget(entry)
            self.event_list_layout.addStretch(1)
            if not events:
                empty = QLabel("No events")
                empty.setObjectName("eventMessage")
                self.event_list_layout.insertWidget(0, empty)
        if self.page_key == "raw":
            self._render_raw(sample, live)
        if time.monotonic() - self.last_refresh > 3 and self.page_key in ("measurements", "storage"):
            self.last_refresh = time.monotonic()
            self._refresh_data()

    def _render_pitot(self, data):
        d = data.get("pitot_diagnostics") or {}
        now = time.monotonic()
        seq = d.get("pitot_sample_seq")
        new = seq is not None and seq != self.pitot_last_seq
        if new:
            self.pitot_last_seq = seq
            self.pitot_last_progress = now
        fresh = bool(
            d
            and data.get("pitot_transport_fresh")
            and d.get("pitot_age_ms", 999999) < 150
            and now - self.pitot_last_progress < 0.3
        )
        valid = fresh and d.get("pitot_read_ok") == 1
        state = (
            "NO ESP32 DIAGNOSTICS"
            if not d
            else "STALE"
            if not fresh
            else "INVALID I2C / STATUS"
            if not valid
            else "CALIBRATING"
            if not d.get("pitot_calibrated")
            else "LIVE"
            if d.get("pitot_valid")
            else "INVALID"
        )
        self.pitot_state.setText(state)
        self.pitot_state.setStyleSheet("color: #20804a" if state == "LIVE" else "color: #c8291e")
        self.pitot_values.setText("\n".join(f"{key}: {value}" for key, value in sorted(d.items())))
        if new and valid:
            values = [
                d.get(k)
                for k in (
                    "pitot_raw_pressure_pa",
                    "pitot_corrected_pressure_pa",
                    "pitot_filtered_pressure_pa",
                    "pitot_airspeed_ms",
                )
            ]
            if all(isinstance(v, (int, float)) and math.isfinite(v) for v in values):
                if self.pitot_history and now - self.pitot_history[-1]["t"] > 0.3:
                    self.pitot_history.append({"t": now - 0.001})
                self.pitot_history.append(
                    dict(
                        t=now,
                        raw=values[0],
                        corrected=values[1],
                        filtered=values[2],
                        speed=values[3] if d.get("pitot_valid") else None,
                    )
                )
        self.pitot_history = [p for p in self.pitot_history if now - p["t"] <= 60]
        pressures = [p[k] for p in self.pitot_history for k in ("raw", "corrected", "filtered") if k in p]
        self.pitot_chart.y_min = min([0.0] + pressures) - 1
        self.pitot_chart.set_points(self.pitot_history, max([1.0] + pressures) + 1)
        self.pitot_speed_chart.set_points(self.pitot_history, self.config.get("graph_max_airspeed_ms", 50))

    def _render_raw(self, sample, live):
        self.raw_empty.setVisible(not live)
        self.raw_card.setVisible(live)
        self.raw_json_card.setVisible(live)
        self.raw_table.setVisible(live)
        self.raw_json.setVisible(live)
        if not live:
            return
        rows = (
            ("Pitot differential pressure", sample.get("differential_pressure_pa"), "Pa", "MEASURED"),
            ("Dynamic pressure", sample.get("dynamic_pressure_pa"), "Pa", "DERIVED"),
            ("Airspeed", sample.get("airspeed_ms"), "m/s", "DERIVED"),
            ("Airspeed", sample.get("airspeed_kmh"), "km/h", "DERIVED"),
            ("Sensor temperature", sample.get("temperature_c"), "°C", "MEASURED"),
            ("Flow stability", sample.get("flow_stability_pct"), "%", "5 S WINDOW"),
            ("Static pressure", None, "Pa", "IN DEVELOPMENT"),
            ("Angle of attack", None, "°", "IN DEVELOPMENT"),
            ("Fan / VFD output", sample.get("fan_output_pct"), "%", "ESP32"),
        )
        self.raw_table.setRowCount(len(rows))
        for row_index, (name, value, unit, state) in enumerate(rows):
            values = (
                name,
                self._fixed(value, 4),
                self._fixed(value, 4),
                unit,
                self._time(sample.get("host_timestamp")),
                state,
            )
            for column, text in enumerate(values):
                self.raw_table.setItem(row_index, column, QTableWidgetItem(str(text)))
        self.raw_json.setPlainText(json.dumps(sample, indent=2, ensure_ascii=False))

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
        self.usb_health.setText(
            "USB storage  ·  "
            + (
                "SIM · CONNECTED"
                if data.get("connected") and data.get("simulated")
                else "CONNECTED"
                if data.get("connected")
                else "DISCONNECTED"
            )
        )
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
            self.measurement_export_badge.setText("EXPORTED" if metadata.get("exported") else "LOCAL COPY")
            self.measurement_export_badge.setObjectName("tagSuccess" if metadata.get("exported") else "tagMuted")
            self.measurement_export_badge.style().unpolish(self.measurement_export_badge)
            self.measurement_export_badge.style().polish(self.measurement_export_badge)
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
            for section in self.measurement_detail_card.findChildren(QPushButton, "measurementSectionToggle"):
                section.setChecked(False)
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
            self._action_result("Recording started · live pitot data"),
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
        save_file = QSaveFile(destination)
        if not save_file.open(QIODevice.OpenModeFlag.WriteOnly):
            self._show_error(f"Could not save measurement data: {save_file.errorString()}")
            return
        url = QUrl(f"http://127.0.0.1:8000/api/measurements/{self.selected_run_id}/files/{filename}")
        reply = self.network.get(QNetworkRequest(url))
        write_error = {"message": None}

        def write_pending_data():
            data = bytes(reply.readAll())
            if data and save_file.write(data) != len(data):
                write_error["message"] = save_file.errorString()

        def finished():
            write_pending_data()
            status = reply.attribute(QNetworkRequest.Attribute.HttpStatusCodeAttribute)
            error = None
            if reply.error() != QNetworkReply.NetworkError.NoError:
                error = reply.errorString()
            elif status and int(status) >= 400:
                error = f"Server returned HTTP {int(status)}"
            reply.deleteLater()
            if error or write_error["message"]:
                save_file.cancelWriting()
                error = error or write_error["message"]
                self._show_error(f"Could not download measurement data: {error}")
                return
            if not save_file.commit():
                self._show_error(f"Could not save measurement data: {save_file.errorString()}")
                return
            self.file_status.setText(f"Complete sample file saved to {destination}")

        reply.readyRead.connect(write_pending_data)
        reply.finished.connect(finished)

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

    def _show_error(self, message):
        QMessageBox.warning(self, "Windtunnel HMI", str(message))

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
