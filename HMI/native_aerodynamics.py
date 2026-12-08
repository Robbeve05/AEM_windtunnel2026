"""Native aerodynamic acquisition and analysis views; all work uses asynchronous HTTP.

Acquisition here records pressure data only. It never starts the fan: physical
START, STOP and RESET remain on the machine.
"""

import json
from urllib.parse import quote, urlencode

from PySide6.QtCore import QPointF, QRectF, Qt, QTimer
from PySide6.QtGui import QColor, QPainter, QPainterPath, QPen
from PySide6.QtWidgets import (
    QCheckBox,
    QComboBox,
    QDoubleSpinBox,
    QFileDialog,
    QFrame,
    QGridLayout,
    QHBoxLayout,
    QHeaderView,
    QLineEdit,
    QListWidget,
    QListWidgetItem,
    QPlainTextEdit,
    QProgressBar,
    QPushButton,
    QScrollArea,
    QSpinBox,
    QTableWidget,
    QTableWidgetItem,
    QTabWidget,
    QToolTip,
    QVBoxLayout,
    QWidget,
)

import theme
from native_components import (
    Card,
    DisclosureSection,
    Notice,
    StatusBadge,
    card_layout,
    set_dynamic_property,
    text_label,
)
from theme import Tone

API = "aerodynamics"
EXPERIMENT_POLL_MS = 500
PANEL_POLL_MS = 800
MAX_COMPARED_EXPERIMENTS = 12
EXPORT_FILES = (
    "analysis_report.pdf",
    "analysis.json",
    "cp_curve.csv",
    "coefficients.csv",
    "raw_data.csv",
    "processed_data.csv",
    "cp_distribution.png",
    "cp_distribution.svg",
    "experiment.json",
)
BUSY_STATES = ("ACQUIRING", "PROCESSING")
ANALYZED_STATUSES = ("FULL", "PARTIAL", "INVALID")


def number(value, digits=4):
    return "Unavailable" if value is None else f"{value:.{digits}g}"


def reynolds_text(value):
    return "Unavailable" if value is None else f"{value:,.0f}"


def spin(minimum, maximum, value, suffix="", decimals=2):
    widget = QDoubleSpinBox()
    widget.setRange(minimum, maximum)
    widget.setDecimals(decimals)
    widget.setValue(value)
    widget.setSuffix(suffix)
    return widget


def table(headers):
    widget = QTableWidget(0, len(headers))
    widget.setHorizontalHeaderLabels(headers)
    widget.setEditTriggers(QTableWidget.EditTrigger.NoEditTriggers)
    widget.verticalHeader().setVisible(False)
    widget.setAlternatingRowColors(True)
    widget.horizontalHeader().setSectionResizeMode(QHeaderView.ResizeMode.ResizeToContents)
    widget.horizontalHeader().setStretchLastSection(True)
    widget.setMinimumHeight(180)
    return widget


def fill_table(widget, rows):
    widget.setRowCount(len(rows))
    for row, values in enumerate(rows):
        for column, value in enumerate(values):
            item = QTableWidgetItem(str(value))
            item.setToolTip(str(value))
            widget.setItem(row, column, item)


def scroll_tab(content):
    """Scrollable tab page. The window paints its surface (HMIWindow._paint_surfaces)."""
    s = theme.current().spacing
    content.layout().setContentsMargins(s.xs, s.md, s.sm, s.md)
    content.layout().setSpacing(s.md)
    scroll = QScrollArea()
    scroll.setObjectName("aerodynamicScroll")
    scroll.setWidgetResizable(True)
    scroll.setFrameShape(QFrame.Shape.NoFrame)
    scroll.setWidget(content)
    return scroll


def titled_card(title, subtitle=None):
    card = Card()
    layout = card_layout(card)
    layout.addWidget(text_label(title, "sectionTitle"))
    if subtitle:
        layout.addWidget(text_label(subtitle, "footnote", wrap=True))
    return card, layout


def value_cell(grid, column, row, caption):
    """Caption above a medium value in a grid; returns the value label."""
    grid.addWidget(text_label(caption, "fieldLabel"), row * 2, column)
    value = text_label("—", "valueMedium")
    grid.addWidget(value, row * 2 + 1, column)
    return value


class AerodynamicPlot(QWidget):
    """Responsive tap plot, inverted Cp and exact point inspection (no invented taps)."""

    LEGEND_ROW_PX = 20

    def __init__(self, polar=False):
        super().__init__()
        self.polar = polar
        self.results = []
        self.upper = self.lower = self.uncertainty = True
        self.hits = []
        self.setMinimumHeight(300)
        self.setMouseTracking(True)

    def set_results(self, results):
        self.results = results
        self.setMinimumHeight(max(300, 245 + self.LEGEND_ROW_PX * len(self.series())))
        self.update()

    def series(self):
        if self.polar:
            groups = {}
            for point in self.results:
                groups.setdefault((point["airfoil"], point["source"]), []).append(point)
            return [
                (
                    f"{foil} [{source}]",
                    index,
                    False,
                    [
                        dict(x_c=p["alpha_deg"], cp=p["cl"], cp_std=0, tap_id=p["experiment_id"])
                        for p in sorted(points, key=lambda p: p["alpha_deg"])
                    ],
                )
                for index, ((foil, source), points) in enumerate(groups.items())
                if len({p["alpha_deg"] for p in points}) >= 2
            ]
        series = []
        for index, result in enumerate(self.results):
            for surface, enabled in (("upper", self.upper), ("lower", self.lower)):
                points = sorted(
                    [p for p in result["cp"] if p["surface"] == surface and p["cp"] is not None], key=lambda p: p["x_c"]
                )
                if enabled and points:
                    name = f"{result['experiment_name']} | {result['alpha_deg']:g}° | {surface} [{result['source']}]"
                    series.append((name, index, surface == "lower", points))
        return series

    def paintEvent(self, _event):
        t = theme.current()
        colors, graph = t.colors, t.graph
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        painter.fillRect(self.rect(), QColor(colors.graph_background))
        font = painter.font()
        font.setPixelSize(t.typography.graph_px)
        painter.setFont(font)
        series = self.series()
        self.hits = []
        if not series:
            painter.setPen(QColor(colors.text_tertiary))
            painter.drawText(
                self.rect().adjusted(25, 10, -25, -10),
                Qt.AlignmentFlag.AlignCenter | Qt.TextFlag.TextWordWrap,
                "Cl–alpha requires full Cl results at two or more distinct angles for one airfoil."
                if self.polar
                else "Select an analysed experiment with valid pressure taps.",
            )
            return
        legend_height = self.LEGEND_ROW_PX * len(series)
        plot = QRectF(65, 22, max(50, self.width() - 90), max(80, self.height() - legend_height - 85))
        values = [
            p["cp"] + sign * (p.get("cp_std") or 0) for _, _, _, points in series for p in points for sign in (-1, 1)
        ]
        low, high = min(values), max(values)
        padding = max(0.15, (high - low) * 0.12)
        low -= padding
        high += padding
        xs = [p["x_c"] for _, _, _, points in series for p in points]
        xmin, xmax = (min(xs) - 1, max(xs) + 1) if self.polar else (0, 1)

        def position(x, y):
            fraction = (y - low) / (high - low)
            # Cp is drawn inverted (negative, suction, up) by aerodynamic convention.
            return QPointF(
                plot.left() + (x - xmin) / (xmax - xmin) * plot.width(),
                plot.top() + (1 - fraction if self.polar else fraction) * plot.height(),
            )

        ticks = 5
        for tick in range(ticks + 1):
            y = low + (high - low) * tick / ticks
            point = position(xmin, y)
            painter.setPen(QPen(QColor(colors.graph_grid), graph.line_width_grid))
            painter.drawLine(QPointF(plot.left(), point.y()), QPointF(plot.right(), point.y()))
            painter.setPen(QColor(colors.graph_axis_text))
            painter.drawText(QRectF(0, point.y() - 10, 57, 20), Qt.AlignmentFlag.AlignRight, f"{y:.2g}")
            x = xmin + (xmax - xmin) * tick / ticks
            painter.drawText(
                QRectF(position(x, low).x() - 25, plot.bottom() + 8, 50, 22), Qt.AlignmentFlag.AlignCenter, f"{x:.2g}"
            )
        painter.drawText(
            QRectF(plot.left(), plot.bottom() + 32, plot.width(), 22),
            Qt.AlignmentFlag.AlignCenter,
            "Angle of attack α [°]" if self.polar else "Normalized chord position x/c [−]",
        )
        painter.save()
        painter.translate(16, plot.center().y())
        painter.rotate(-90)
        painter.drawText(
            QRectF(-100, -12, 200, 24),
            Qt.AlignmentFlag.AlignCenter,
            "Lift coefficient Cl [−]" if self.polar else "Pressure coefficient Cp [−]",
        )
        painter.restore()
        palette = colors.graph_series
        for index, (name, color_index, dashed, points) in enumerate(series):
            color = QColor(palette[color_index % len(palette)])
            pen = QPen(color, graph.line_width_secondary, Qt.PenStyle.DashLine if dashed else Qt.PenStyle.SolidLine)
            painter.setPen(pen)
            path = QPainterPath()
            for point_index, point in enumerate(points):
                pos = position(point["x_c"], point["cp"])
                path.moveTo(pos) if point_index == 0 else path.lineTo(pos)
                painter.setBrush(color)
                painter.drawEllipse(pos, graph.marker_radius, graph.marker_radius)
                if self.uncertainty and point.get("cp_std"):
                    painter.drawLine(
                        position(point["x_c"], point["cp"] - point["cp_std"]),
                        position(point["x_c"], point["cp"] + point["cp_std"]),
                    )
                self.hits.append(
                    (
                        pos,
                        f"{name}\n{point['tap_id']} | x: {point['x_c']:.4g} | value: {point['cp']:.4g}"
                        f"\nσ: {number(point.get('cp_std'))}",
                    )
                )
            painter.setBrush(Qt.BrushStyle.NoBrush)
            painter.drawPath(path)
            y = self.height() - legend_height + index * self.LEGEND_ROW_PX
            painter.drawLine(QPointF(66, y + 8), QPointF(92, y + 8))
            painter.setPen(QColor(colors.text_secondary))
            painter.drawText(QRectF(100, y - 2, self.width() - 110, 20), Qt.AlignmentFlag.AlignLeft, name)

    def mouseMoveEvent(self, event):
        for position, text in self.hits:
            if (position - event.position()).manhattanLength() < 15:
                QToolTip.showText(event.globalPosition().toPoint(), text, self)
                return
        QToolTip.hideText()


class AerodynamicExperimentCard(Card):
    """Set up one pressure experiment and step through its workflow.

    The next workflow step is highlighted; every other step stays available
    only when the experiment state allows it.
    """

    def __init__(self, hmi):
        super().__init__()
        self.hmi = hmi
        self.identifier = None
        self.polling = False
        self.detail = None
        s = theme.current().spacing
        layout = card_layout(self, s.md)
        heading = QHBoxLayout()
        title = QVBoxLayout()
        title.setSpacing(1)
        title.addWidget(text_label("New experiment", "sectionTitle"))
        title.addWidget(text_label("Pressure acquisition only · never starts the fan", "footnote"))
        heading.addLayout(title)
        heading.addStretch(1)
        self.state_badge = StatusBadge("IDLE", Tone.INACTIVE)
        heading.addWidget(self.state_badge, 0, Qt.AlignmentFlag.AlignTop)
        layout.addLayout(heading)
        grid = QGridLayout()
        grid.setHorizontalSpacing(s.md)
        grid.setVerticalSpacing(s.xs)
        self.name = QLineEdit()
        self.name.setPlaceholderText("e.g. Wing_alpha_5")
        self.airfoil = QLineEdit()
        self.airfoil.setPlaceholderText("e.g. NACA 0012")
        self.chord = spin(0.1, 10000, 100, " mm")
        self.alpha = spin(-90, 90, 0, " °")
        self.duration = spin(0.05, 3600, 5, " s")
        self.source = QComboBox()
        self.source.addItems(["Physical — adapter not configured", "SIMULATION — synthetic pressure data"])
        for index, (caption, field) in enumerate(
            (
                ("Experiment name", self.name),
                ("Airfoil", self.airfoil),
                ("Data source", self.source),
                ("Angle of attack α", self.alpha),
                ("Chord", self.chord),
                ("Averaging duration", self.duration),
            )
        ):
            grid.addWidget(text_label(caption, "fieldLabel"), index // 3 * 2, index % 3)
            grid.addWidget(field, index // 3 * 2 + 1, index % 3)
        for column in range(3):
            grid.setColumnStretch(column, 1)
        layout.addLayout(grid)
        self.description = QLineEdit()
        self.description.setPlaceholderText("Optional description")
        layout.addWidget(self.description)
        layout.addWidget(self._build_advanced())
        actions = QHBoxLayout()
        actions.setSpacing(s.sm)
        self.prepare = QPushButton("1  Prepare")
        self.start = QPushButton("2  Start acquisition")
        self.stop = QPushButton("Stop acquisition")
        self.analyze = QPushButton("3  Run analysis")
        self.view = QPushButton("4  Show Cp distribution")
        self.start.setToolTip("Starts pressure acquisition only; never starts the fan.")
        for button in (self.prepare, self.start, self.stop, self.analyze, self.view):
            actions.addWidget(button)
        actions.addStretch(1)
        layout.addLayout(actions)
        self.progress = QProgressBar()
        self.progress.setRange(0, 100)
        self.progress.setTextVisible(False)
        self.progress.setFixedHeight(6)
        layout.addWidget(self.progress)
        self.state = text_label(
            "Physical acquisition is unavailable until a real pressure adapter is configured.", "footnote", wrap=True
        )
        layout.addWidget(self.state)
        self.prepare.clicked.connect(self.prepare_experiment)
        self.start.clicked.connect(lambda: self.action("start"))
        self.stop.clicked.connect(lambda: self.action("stop"))
        self.analyze.clicked.connect(lambda: self.action("analyze"))
        self.view.clicked.connect(self.view_results)
        self.timer = QTimer(self)
        self.timer.setInterval(EXPERIMENT_POLL_MS)
        self.timer.timeout.connect(self.poll)
        self.timer.start()
        self.set_state(None)

    def _build_advanced(self):
        content = QWidget()
        grid = QGridLayout(content)
        s = theme.current().spacing
        grid.setContentsMargins(s.md, 0, 0, 0)
        grid.setHorizontalSpacing(s.md)
        grid.setVerticalSpacing(s.xs)
        self.rate = spin(1, 100, 20, " Hz")
        self.sim_speed = spin(0.1, 40, 15, " m/s")
        self.noise = spin(0, 100, 0.1, " Pa", 3)
        self.seed = QSpinBox()
        self.seed.setRange(0, 2147483647)
        self.seed.setValue(42)
        for column, (caption, field) in enumerate(
            (
                ("Sampling rate", self.rate),
                ("Synthetic airspeed", self.sim_speed),
                ("Synthetic noise σ", self.noise),
                ("Deterministic seed", self.seed),
            )
        ):
            grid.addWidget(text_label(caption, "fieldLabel"), 0, column)
            grid.addWidget(field, 1, column)
        grid.addWidget(text_label("Pressure tap configuration (JSON)", "fieldLabel"), 2, 0, 1, 4)
        self.taps = QPlainTextEdit()
        self.taps.setObjectName("codeText")
        self.taps.setMaximumHeight(140)
        self.taps.setPlaceholderText(
            "Optional tap JSON array: tap_id, surface, x_c, z_c, channel, enabled, sensor_config, calibration.\n"
            "Blank simulation uses an explicit synthetic diamond fixture, not validated airfoil geometry."
        )
        grid.addWidget(self.taps, 3, 0, 1, 4)
        self.advanced = DisclosureSection("Sampling, taps and simulation settings", content)
        self.advanced_toggle = self.advanced.toggle
        return self.advanced

    def configuration(self):
        taps = json.loads(self.taps.toPlainText()) if self.taps.toPlainText().strip() else []
        return dict(
            name=self.name.text().strip(),
            airfoil=self.airfoil.text().strip(),
            chord_mm=self.chord.value(),
            alpha_deg=self.alpha.value(),
            averaging_s=self.duration.value(),
            description=self.description.text(),
            source="simulation" if self.source.currentIndex() == 1 else "physical",
            taps=taps,
            sample_rate_hz=self.rate.value(),
            simulation_airspeed_ms=self.sim_speed.value(),
            simulation_noise_pa=self.noise.value(),
            simulation_seed=self.seed.value(),
        )

    def prepare_experiment(self):
        try:
            body = self.configuration()
        except (ValueError, TypeError) as exc:
            self.state.setText("Invalid tap configuration: " + str(exc))
            return
        self.prepare.setEnabled(False)
        self.hmi._post(API + "/experiments", body, self.received)

    def action(self, action):
        if self.identifier:
            self.hmi._post(API + "/experiments/" + self.identifier + "/" + action, {}, self.received)

    def received(self, data, error):
        self.prepare.setEnabled(True)
        if error:
            self.state.setText("Request failed: " + error)
            return
        new_experiment = data["metadata"]["id"] != self.identifier
        self.detail = data
        self.identifier = data["metadata"]["id"]
        self.set_state(data)
        panel = getattr(self.hmi, "aerodynamic_panel", None)
        if panel is not None:
            # Results below always follow the experiment being worked on.
            panel.select_identifier(self.identifier) if new_experiment else panel.refresh()

    def set_state(self, detail):
        metadata = detail["metadata"] if detail else {}
        state = metadata.get("state", "IDLE")
        analysis = metadata.get("analysis_status")
        if detail:
            self.state.setText(
                f"{metadata['source'].upper()} · Analysis: {analysis} · "
                + str(metadata.get("error") or metadata.get("message") or metadata["id"])
            )
        if metadata.get("error"):
            tone = Tone.ALARM
        elif state in BUSY_STATES:
            tone = Tone.WARNING
        elif state == "COMPLETED":
            tone = Tone.NORMAL
        else:
            tone = Tone.INACTIVE
        self.state_badge.set_status(state, tone)
        self.progress.setValue(int(metadata.get("progress", 0)))
        busy = state in BUSY_STATES
        self.prepare.setEnabled(not busy)
        physical_ok = bool(detail and detail.get("physical_available"))
        self.start.setEnabled(state == "PREPARED" and (metadata.get("source") == "simulation" or physical_ok))
        self.stop.setEnabled(state == "ACQUIRING")
        self.analyze.setEnabled(state == "COMPLETED")
        self.view.setEnabled(bool(detail))
        analysed = analysis in ANALYZED_STATUSES
        if state == "PREPARED":
            next_step = self.start
        elif state == "ACQUIRING":
            next_step = self.stop
        elif state == "COMPLETED":
            next_step = self.view if analysed else self.analyze
        else:
            next_step = self.prepare
        for button in (self.prepare, self.start, self.stop, self.analyze, self.view):
            set_dynamic_property(button, "emphasis", "primary" if button is next_step else "")

    def poll(self):
        if (
            self.identifier
            and not self.polling
            and (self.isVisible() or self.detail["metadata"]["state"] in BUSY_STATES)
        ):
            self.polling = True
            identifier = self.identifier

            def done(data, error):
                self.polling = False
                if identifier != self.identifier:
                    return
                if error:
                    self.state.setText("Backend unavailable: " + error)
                    self.start.setEnabled(False)
                    self.analyze.setEnabled(False)
                else:
                    previous = self.detail["metadata"]["state"]
                    self.detail = data
                    self.set_state(data)
                    if previous != data["metadata"]["state"] and hasattr(self.hmi, "aerodynamic_panel"):
                        self.hmi.aerodynamic_panel.refresh()

            self.hmi._get(API + "/experiments/" + identifier, done)

    def view_results(self):
        self.hmi._show_page("cp")
        panel = self.hmi.aerodynamic_panel
        panel.select_identifier(self.identifier)
        panel.tabs.setCurrentIndex(1)


class AerodynamicAnalysisPanel(QWidget):
    """Experiment selection, results, Cp distribution, coefficients and comparison."""

    def __init__(self, hmi, experiment_card):
        super().__init__()
        self.setObjectName("aerodynamicPanel")
        self.hmi = hmi
        self.experiment_card = experiment_card
        self.identifier = None
        self.experiments = []
        self.detail = None
        self.pending_selection = None
        self.loading = False
        self.signature = None
        s = theme.current().spacing
        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(s.sm)
        self.tabs = QTabWidget()
        self.tabs.setDocumentMode(True)
        layout.addWidget(self.tabs, 1)
        self.tabs.addTab(scroll_tab(self._build_overview_tab()), "Overview")
        self.tabs.addTab(scroll_tab(self._build_cp_tab()), "Cp Distribution")
        self.tabs.addTab(scroll_tab(self._build_coefficient_tab()), "Aerodynamic Coefficients")
        self.tabs.addTab(scroll_tab(self._build_compare_tab()), "Compare")
        self.selector.currentIndexChanged.connect(self.selection_changed)
        self.timer = QTimer(self)
        self.timer.setInterval(PANEL_POLL_MS)
        self.timer.timeout.connect(self.poll)
        self.timer.start()
        self.analyze_button.setEnabled(False)
        self.export_button.setEnabled(False)
        QTimer.singleShot(0, self.refresh)

    # ------------------------------------------------------------------ tabs

    def _build_overview_tab(self):
        s = theme.current().spacing
        content = QWidget()
        box = QVBoxLayout(content)
        box.addWidget(self.experiment_card)
        results, results_box = titled_card("Results")
        header = QHBoxLayout()
        header.setSpacing(s.sm)
        self.selector = QComboBox()
        self.selector.setMinimumWidth(230)
        self.selector.setToolTip("Experiment shown in all tabs")
        refresh = QPushButton("Refresh")
        refresh.setObjectName("plainButton")
        refresh.clicked.connect(self.refresh)
        header.addWidget(self.selector, 1)
        header.addWidget(refresh)
        results_box.addLayout(header)
        self.message = Notice("Select an experiment or prepare one above.", Tone.INACTIVE)
        results_box.addWidget(self.message)
        key_results = QGridLayout()
        key_results.setHorizontalSpacing(s.xl)
        key_results.setVerticalSpacing(s.xs)
        self.key_values = {}
        for index, (key, caption) in enumerate(
            (
                ("airspeed", "Mean airspeed [m/s]"),
                ("dynamic", "Dynamic pressure [Pa]"),
                ("reynolds", "Reynolds number"),
                ("alpha", "Angle of attack [°]"),
                ("cl", "Cl"),
                ("cm", "Cm"),
                ("samples", "Valid samples"),
                ("quality", "Measurement quality"),
            )
        ):
            self.key_values[key] = value_cell(key_results, index % 4, index // 4, caption)
        for column in range(4):
            key_results.setColumnStretch(column, 1)
        results_box.addLayout(key_results)
        actions = QHBoxLayout()
        actions.setSpacing(s.sm)
        self.analyze_button = QPushButton("Rerun analysis")
        self.analyze_button.clicked.connect(self.analyze)
        actions.addWidget(self.analyze_button)
        actions.addStretch(1)
        self.export_choice = QComboBox()
        self.export_choice.addItems(EXPORT_FILES)
        self.export_button = QPushButton("Export")
        self.export_button.clicked.connect(lambda: self.download(self.export_choice.currentText()))
        actions.addWidget(text_label("Export file", "fieldLabel"))
        actions.addWidget(self.export_choice)
        actions.addWidget(self.export_button)
        results_box.addLayout(actions)
        self.summary = table(["Measurement / analysis", "Value"])
        self.summary.setMinimumHeight(320)
        results_box.addWidget(DisclosureSection("All experiment details", self.summary))
        results_box.addWidget(DisclosureSection("Analysis settings", self._build_analysis_settings()))
        box.addWidget(results)
        box.addStretch(1)
        return content

    def _build_analysis_settings(self):
        s = theme.current().spacing
        content = QWidget()
        grid = QGridLayout(content)
        grid.setContentsMargins(s.md, 0, 0, 0)
        grid.setHorizontalSpacing(s.md)
        grid.setVerticalSpacing(s.xs)
        self.qmin = spin(1, 10000, 1, " Pa")
        self.minimum_samples = QSpinBox()
        self.minimum_samples.setRange(2, 1000000)
        self.minimum_samples.setValue(5)
        self.reference_age = spin(0.001, 10, 0.1, " s", 3)
        self.moment_reference = spin(0, 1, 0.25, " c")
        for column, (caption, field) in enumerate(
            (
                ("Minimum q", self.qmin),
                ("Samples per tap", self.minimum_samples),
                ("Max reference age", self.reference_age),
                ("Moment reference x/c", self.moment_reference),
            )
        ):
            grid.addWidget(text_label(caption, "fieldLabel"), 0, column)
            grid.addWidget(field, 1, column)
        grid.addWidget(text_label("Used by Run / Rerun analysis.", "footnote"), 2, 0, 1, 4)
        return content

    def _build_cp_tab(self):
        s = theme.current().spacing
        content = QWidget()
        box = QVBoxLayout(content)
        card, cpbox = titled_card("Pressure distribution")
        self.cp_metadata = text_label("", "footnote", wrap=True)
        cpbox.addWidget(self.cp_metadata)
        toggles = QHBoxLayout()
        toggles.setSpacing(s.lg)
        self.cp_plot = AerodynamicPlot()
        for caption, attribute in (
            ("Upper surface", "upper"),
            ("Lower surface (dashed)", "lower"),
            ("Standard deviation", "uncertainty"),
        ):
            toggle = QCheckBox(caption)
            toggle.setChecked(True)
            toggle.toggled.connect(lambda enabled, attr=attribute: self.toggle_surface(attr, enabled))
            toggles.addWidget(toggle)
        toggles.addStretch(1)
        cpbox.addLayout(toggles)
        cpbox.addWidget(self.cp_plot, 2)
        cpbox.addWidget(
            text_label(
                "Dots are measured taps, connected piecewise-linearly without endpoint extrapolation. "
                "Hover over a dot to inspect it.",
                "footnote",
                wrap=True,
            )
        )
        self.cp_table = table(["Tap", "Surface", "x/c", "Cp", "σ Cp", "Mean p [Pa]", "σ p [Pa]", "Samples", "Validity"])
        cpbox.addWidget(DisclosureSection("Tap values", self.cp_table))
        box.addWidget(card, 1)
        return content

    def _build_coefficient_tab(self):
        s = theme.current().spacing
        content = QWidget()
        box = QVBoxLayout(content)
        metrics = QHBoxLayout()
        metrics.setSpacing(s.md)
        self.coefficient_labels = {}
        self.coefficient_status = {}
        for key in ("cl", "cn", "ca", "cm", "cd"):
            card = Card()
            cell = card_layout(card, s.xxs)
            cell.addWidget(text_label(key.capitalize(), "fieldLabel"))
            value = text_label("Unavailable", "valueMedium")
            status = text_label("", "footnote")
            cell.addWidget(value)
            cell.addWidget(status)
            self.coefficient_labels[key] = value
            self.coefficient_status[key] = status
            metrics.addWidget(card)
        box.addLayout(metrics)
        card, polar_box = titled_card(
            "Lift curve Cl–α",
            "Full pressure-integration results only. Choose experiments in Compare. "
            "Total Cd is unavailable from pressure alone.",
        )
        self.polar = AerodynamicPlot(polar=True)
        polar_box.addWidget(self.polar, 1)
        self.coefficient_notes = text_label("", "footnote", wrap=True)
        polar_box.addWidget(DisclosureSection("Coefficient notes", self.coefficient_notes))
        box.addWidget(card, 1)
        return content

    def _build_compare_tab(self):
        s = theme.current().spacing
        content = QWidget()
        box = QVBoxLayout(content)
        card, comparebox = titled_card("Compare experiments", "Select 1 to 12 completed, analysed experiments.")
        filters = QHBoxLayout()
        filters.setSpacing(s.sm)
        self.filters = {}
        for key, caption in (("airfoil", "Airfoil"), ("name", "Experiment name"), ("date", "Date YYYY-MM-DD")):
            field = QLineEdit()
            field.setPlaceholderText(caption)
            self.filters[key] = field
            filters.addWidget(field)
        self.alpha_min = spin(-90, 90, -90, " °")
        self.alpha_max = spin(-90, 90, 90, " °")
        filters.addWidget(text_label("α from", "fieldLabel"))
        filters.addWidget(self.alpha_min)
        filters.addWidget(text_label("to", "fieldLabel"))
        filters.addWidget(self.alpha_max)
        filter_button = QPushButton("Filter")
        filter_button.clicked.connect(self.refresh)
        filters.addWidget(filter_button)
        comparebox.addLayout(filters)
        choose = QHBoxLayout()
        self.compare_list = QListWidget()
        self.compare_list.setMaximumHeight(115)
        choose.addWidget(self.compare_list, 1)
        compare_button = QPushButton("Compare selected")
        compare_button.setObjectName("primaryButton")
        compare_button.clicked.connect(self.compare_selected)
        choose.addWidget(compare_button, 0, Qt.AlignmentFlag.AlignTop)
        comparebox.addLayout(choose)
        self.compare_warning = text_label("", "footnote", wrap=True)
        comparebox.addWidget(self.compare_warning)
        self.compare_conditions = table(
            [
                "Experiment / source",
                "Airfoil",
                "α [°]",
                "V [m/s]",
                "q [Pa]",
                "ρ [kg/m³]",
                "Chord [mm]",
                "Cl",
                "Cn",
                "Ca",
                "Cm",
                "Quality",
            ]
        )
        self.compare_conditions.setMaximumHeight(180)
        comparebox.addWidget(self.compare_conditions)
        self.compare_cp = AerodynamicPlot()
        comparebox.addWidget(self.compare_cp, 1)
        self.compare_polar = AerodynamicPlot(polar=True)
        comparebox.addWidget(self.compare_polar, 1)
        box.addWidget(card)
        return content

    # ------------------------------------------------------------------ behaviour

    def toggle_surface(self, attribute, enabled):
        setattr(self.cp_plot, attribute, enabled)
        self.cp_plot.update()

    def refresh(self):
        query = {key: field.text().strip() for key, field in self.filters.items()}
        query.update(alpha_min=self.alpha_min.value(), alpha_max=self.alpha_max.value())

        def received(data, error):
            if error:
                self.message.set_message("Cannot load experiments: " + error, Tone.ALARM)
                return
            self.experiments = data
            selected = self.pending_selection or self.identifier
            checked = {
                self.compare_list.item(i).data(Qt.ItemDataRole.UserRole)
                for i in range(self.compare_list.count())
                if self.compare_list.item(i).checkState() == Qt.CheckState.Checked
            }
            self.selector.blockSignals(True)
            self.selector.clear()
            self.compare_list.clear()
            for run in data:
                config = run["configuration"]
                name = f"{run['name']} | {config['alpha_deg']:g}° | {run['source'].upper()} | {run['state']}"
                self.selector.addItem(name, run["id"])
                if run["state"] == "COMPLETED" and run["analysis_status"] in ANALYZED_STATUSES:
                    item = QListWidgetItem(name)
                    item.setData(Qt.ItemDataRole.UserRole, run["id"])
                    item.setFlags(item.flags() | Qt.ItemFlag.ItemIsUserCheckable)
                    item.setCheckState(Qt.CheckState.Checked if run["id"] in checked else Qt.CheckState.Unchecked)
                    self.compare_list.addItem(item)
            index = self.selector.findData(selected)
            self.selector.setCurrentIndex(index if index >= 0 else (0 if data else -1))
            self.selector.blockSignals(False)
            self.pending_selection = None
            self.signature = None
            self.selection_changed()

        self.hmi._get(API + "/experiments?" + urlencode(query), received)

    def select_identifier(self, identifier):
        self.pending_selection = identifier
        for field in self.filters.values():
            field.clear()
        self.alpha_min.setValue(-90)
        self.alpha_max.setValue(90)
        self.refresh()

    def selection_changed(self):
        self.identifier = self.selector.currentData()
        self.signature = None
        self.detail = None
        self.analyze_button.setEnabled(False)
        self.export_button.setEnabled(False)
        fill_table(self.summary, [])
        fill_table(self.cp_table, [])
        for value in self.key_values.values():
            value.setText("—")
        self.cp_metadata.clear()
        self.coefficient_notes.clear()
        for key, field in self.coefficient_labels.items():
            field.setText("Unavailable")
            field.setToolTip("Select a completed analysis")
            self.coefficient_status[key].clear()
        self.message.set_message(
            "Loading selected experiment…" if self.identifier else "Prepare an experiment above.", Tone.INACTIVE
        )
        self.cp_plot.set_results([])
        self.polar.set_results([])
        self.poll(force=True)

    def poll(self, force=False):
        if not self.identifier or self.loading or (not force and not self.isVisible()):
            return
        identifier = self.identifier
        self.loading = True

        def received(data, error):
            self.loading = False
            if identifier != self.identifier:
                return
            if error:
                self.message.set_message("Backend unavailable: " + error, Tone.ALARM)
                self.analyze_button.setEnabled(False)
                return
            self.detail = data
            metadata = data["metadata"]
            signature = (
                metadata["id"],
                metadata["state"],
                metadata["analysis_status"],
                metadata.get("analysis_revision"),
                metadata.get("progress"),
                metadata.get("error"),
            )
            if signature != self.signature:
                self.signature = signature
                self.render(data)

        self.hmi._get(API + "/experiments/" + identifier, received)

    def render(self, detail):
        meta = detail["metadata"]
        config = meta["configuration"]
        result = detail["analysis"]
        summary = result["summary"] if result else {}
        quality = result["quality"] if result else {}
        source = (
            "SIMULATION — SYNTHETIC DATA; not validated airfoil performance"
            if meta["simulated"]
            else "PHYSICAL ACQUISITION"
        )
        if meta.get("error"):
            tone = Tone.ALARM
        elif meta["simulated"]:
            tone = Tone.WARNING
        else:
            tone = Tone.INACTIVE
        self.message.set_message(
            f"{source}\n{meta['state']} · Analysis: {meta['analysis_status']} · Progress {meta.get('progress', 0)}%"
            + ("\n" + str(meta["error"]) if meta.get("error") else ""),
            tone,
        )
        coefficients = result["coefficients"] if result else {}
        key_values = {
            "airspeed": number(summary.get("mean_airspeed_ms")),
            "dynamic": number(summary.get("mean_dynamic_pressure_pa")),
            "reynolds": reynolds_text(summary.get("actual_reynolds")),
            "alpha": number(config["alpha_deg"]),
            "cl": number((coefficients.get("cl") or {}).get("value")),
            "cm": number((coefficients.get("cm") or {}).get("value")),
            "samples": str(summary.get("valid_samples", "—")),
            "quality": str(quality.get("status", "Not analysed")),
        }
        for key, text in key_values.items():
            self.key_values[key].setText(text)
        rows = [
            ("Experiment", meta["name"]),
            ("Identifier", meta["id"]),
            ("Airfoil", config["airfoil"]),
            ("Angle of attack [°]", number(config["alpha_deg"])),
            ("Chord [mm]", number(config["chord_mm"])),
            ("Timestamp", meta["timestamp"]),
            ("Duration [s]", number(meta["duration_s"])),
            ("Mean airspeed [m/s]", number(summary.get("mean_airspeed_ms"))),
            ("Air density [kg/m³]", number(summary.get("air_density_kg_m3", meta["air_density_kg_m3"]))),
            ("Dynamic pressure [Pa]", number(summary.get("mean_dynamic_pressure_pa"))),
            ("Requested Reynolds number", number(summary.get("requested_reynolds"))),
            ("Actual Reynolds number (measured speed)", number(summary.get("actual_reynolds"))),
            ("Temperature used [°C]", number(summary.get("temperature_c"))),
            ("Dynamic viscosity [Pa·s]", number(summary.get("dynamic_viscosity_pa_s"))),
            ("Applied airspeed setpoint [m/s]", number(summary.get("applied_airspeed_setpoint_ms"))),
            ("Valid samples", summary.get("valid_samples", "Not analyzed")),
            ("Pressure taps", summary.get("tap_count", len(config["taps"]))),
            ("Sensor validity", quality.get("sensor_validity", "Not validated")),
            ("Measurement quality", quality.get("status", "Not analyzed")),
            ("Analysis status", meta["analysis_status"]),
            (
                "Available coefficients",
                ", ".join(k.capitalize() for k, v in coefficients.items() if v["value"] is not None)
                if result
                else "None",
            ),
            ("Description", config["description"]),
            ("Warnings", "\n".join(quality.get("warnings", []))),
        ]
        fill_table(self.summary, rows)
        self.analyze_button.setEnabled(meta["state"] == "COMPLETED")
        self.analyze_button.setText("Rerun analysis" if result else "Run analysis")
        self.export_button.setEnabled(meta["state"] == "COMPLETED")
        for index in range(self.export_choice.count()):
            self.export_choice.model().item(index).setEnabled(self.export_choice.itemText(index) in detail["files"])
        self.cp_metadata.setText(
            f"{meta['name']} | {config['airfoil']} | α {config['alpha_deg']:g}° | chord {config['chord_mm']:g} mm"
            f" | V {number(summary.get('mean_airspeed_ms'))} m/s | {source}"
        )
        self.cp_plot.set_results([result] if result else [])
        fill_table(
            self.cp_table,
            [
                [
                    p["tap_id"],
                    p["surface"],
                    number(p["x_c"]),
                    number(p["cp"]),
                    number(p["cp_std"]),
                    number(p["mean_pressure_pa"], 7),
                    number(p["pressure_std_pa"]),
                    p["valid_sample_count"],
                    "Valid" if p["valid"] else "Insufficient samples",
                ]
                for p in result["cp"]
            ]
            if result
            else [],
        )
        for key, field in self.coefficient_labels.items():
            coefficient = coefficients.get(key) or dict(
                value=None, status="UNAVAILABLE", reason="Run analysis on valid pressure data"
            )
            field.setText(number(coefficient["value"]))
            field.setToolTip(coefficient["reason"])
            self.coefficient_status[key].setText(coefficient["status"])
        self.coefficient_notes.setText(
            "\n".join(f"{key.capitalize()}: {value['reason']}" for key, value in coefficients.items())
            if result
            else "No analysed pressure data."
        )
        matching = [
            run["id"]
            for run in self.experiments
            if run["configuration"]["airfoil"] == config["airfoil"]
            and run.get("analysis_status") == "FULL"
            and run["source"] == meta["source"]
        ][:MAX_COMPARED_EXPERIMENTS]
        if len(matching) >= 2:
            selected = self.identifier
            self.hmi._post(
                API + "/compare",
                {"identifiers": matching},
                lambda data, error: (
                    self.polar.set_results(data["cl_alpha"]) if not error and selected == self.identifier else None
                ),
            )

    def analyze(self):
        if not self.identifier:
            return
        self.analyze_button.setEnabled(False)
        body = dict(
            minimum_q_pa=self.qmin.value(),
            minimum_samples_per_tap=self.minimum_samples.value(),
            max_reference_age_s=self.reference_age.value(),
            moment_reference_x_c=self.moment_reference.value(),
        )

        def done(_data, error):
            if error:
                self.message.set_message("Analysis failed: " + error, Tone.ALARM)
            self.signature = None
            self.poll(force=True)

        self.hmi._post(API + "/experiments/" + self.identifier + "/analyze", body, done)

    def compare_selected(self):
        ids = [
            self.compare_list.item(i).data(Qt.ItemDataRole.UserRole)
            for i in range(self.compare_list.count())
            if self.compare_list.item(i).checkState() == Qt.CheckState.Checked
        ]
        if not 1 <= len(ids) <= MAX_COMPARED_EXPERIMENTS:
            self.compare_warning.setText("Select between 1 and 12 completed, analysed experiments.")
            return

        def done(data, error):
            if error:
                self.compare_warning.setText(error)
                return
            self.compare_warning.setText("\n".join(data["warnings"]) or "Measurement conditions comparable.")
            self.compare_cp.set_results(data["experiments"])
            self.compare_polar.set_results(data["cl_alpha"])
            self.polar.set_results(data["cl_alpha"])
            fill_table(
                self.compare_conditions,
                [
                    [
                        r["experiment_name"] + " / " + r["source"],
                        r["airfoil"],
                        number(r["alpha_deg"]),
                        number(r["summary"]["mean_airspeed_ms"]),
                        number(r["summary"]["mean_dynamic_pressure_pa"]),
                        number(r["summary"]["air_density_kg_m3"]),
                        number(r["chord_mm"]),
                        *(number(r["coefficients"][k]["value"]) for k in ("cl", "cn", "ca", "cm")),
                        r["status"],
                    ]
                    for r in data["experiments"]
                ],
            )

        self.hmi._post(API + "/compare", {"identifiers": ids}, done)

    def download(self, filename):
        if not self.identifier or not self.detail or filename not in self.detail["files"]:
            self.message.set_message(
                "This result file is unavailable. Complete acquisition and analysis first.", Tone.WARNING
            )
            return
        path, _ = QFileDialog.getSaveFileName(self, "Export aerodynamic result", self.identifier + "_" + filename)
        if not path:
            return

        def done(error):
            if error:
                self.message.set_message("Export failed: " + error, Tone.ALARM)
            else:
                self.message.set_message("Exported " + path, Tone.NORMAL)

        self.hmi.api.download(
            API + "/experiments/" + quote(self.identifier, safe="") + "/files/" + filename, path, done
        )
