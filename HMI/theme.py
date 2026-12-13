"""Authoritative design system for the native PySide6 HMI.

Every colour, font size, spacing value, radius and widget dimension used by the
operator interface is defined here, once. Widgets select a role through their
Qt object name (for example ``card`` or ``primaryButton``) or a dynamic
property (``tone``); they never define their own colours or sizes.

See HMI_DESIGN_STANDARD.md in the repository root for the rules behind these
tokens. This module only affects presentation: it contains no machine,
communication or safety logic.
"""

from __future__ import annotations

from dataclasses import dataclass
from enum import StrEnum
from pathlib import Path

from PySide6.QtGui import QColor, QFontDatabase, QPalette
from PySide6.QtWidgets import QWidget

# Neutral-grey chevrons for combo and spin boxes; Qt needs image files once these
# sub-controls are styled.
ICON_DIRECTORY = Path(__file__).resolve().parent / "static" / "icons"


class ThemeMode(StrEnum):
    LIGHT = "light"
    DARK = "dark"


class Tone(StrEnum):
    """Status severity. Colour always duplicates a status word, never replaces it."""

    NORMAL = "normal"  # Expected operation: READY, RUNNING, OK, ONLINE.
    WARNING = "warning"  # Attention needed, not an alarm: WAIT, INIT, CHECKING.
    ALARM = "alarm"  # Abnormal: FAULT, E-STOP, telemetry lost. Reserved, never decorative.
    INACTIVE = "inactive"  # Idle, unavailable, not applicable.


@dataclass(frozen=True)
class ColorTokens:
    # Surfaces
    background: str  # Window and page workspace.
    surface: str  # Cards, tables, plots.
    surface_secondary: str  # Navigation sidebar, inspector, table headers.
    surface_tertiary: str  # Inset groups and hover fills.
    border: str
    separator: str
    # Text
    text_primary: str
    text_secondary: str
    text_tertiary: str
    text_on_accent: str
    # Accent (interaction only; never a status colour)
    accent: str
    accent_hover: str
    accent_subtle: str
    # Inputs
    input_background: str
    input_text: str
    input_border: str
    input_disabled_background: str
    # Status tones: foreground, background, border
    normal: str
    normal_background: str
    normal_border: str
    warning: str
    warning_background: str
    warning_border: str
    alarm: str
    alarm_background: str
    alarm_border: str
    alarm_text: str  # Alarm word as plain text on a neutral surface.
    inactive: str
    inactive_background: str
    inactive_border: str
    # Signal tower lamps (mirror the physical ESP32 tower; meaning comes from position and label)
    lamp_green: str
    lamp_yellow: str
    lamp_red: str
    lamp_off: str
    lamp_unknown: str
    # Graphs
    graph_background: str
    graph_grid: str
    graph_axis_text: str
    graph_reference: str  # Dashed reference series, e.g. rolling mean.
    graph_series: tuple[str, ...]  # Categorical series, colour-vision-deficiency friendly order.
    selection_background: str


# Avans Hogeschool house red, already used by the previous HMI. It is the brand and
# interaction accent; alarms are shown as a filled badge with a status word, so they stay
# distinguishable from accented controls.
AVANS_RED = "#c8291e"

LIGHT_COLORS = ColorTokens(
    background="#f5f5f7",
    surface="#ffffff",
    surface_secondary="#efeff2",
    surface_tertiary="#e8e8ed",
    border="#d2d2d7",
    separator="#e5e5ea",
    text_primary="#1d1d1f",
    text_secondary="#6e6e73",
    text_tertiary="#8e8e93",
    text_on_accent="#ffffff",
    accent=AVANS_RED,
    accent_hover="#a8221a",
    accent_subtle="#fbebe9",
    input_background="#ffffff",
    input_text="#1d1d1f",
    input_border="#c7c7cc",
    input_disabled_background="#f2f2f4",
    normal="#1e7a3c",
    normal_background="#e7f4ea",
    normal_border="#b9dcc3",
    warning="#8a5300",
    warning_background="#fff4e0",
    warning_border="#f0d29c",
    alarm="#ffffff",
    alarm_background="#b3001b",
    alarm_border="#b3001b",
    alarm_text="#b3001b",
    inactive="#6e6e73",
    inactive_background="#efeff2",
    inactive_border="#d8d8dc",
    lamp_green="#2fa24f",
    lamp_yellow="#e0a100",
    lamp_red="#d70015",
    lamp_off="#d1d1d6",
    lamp_unknown="#8e8e93",
    graph_background="#ffffff",
    graph_grid="#ebebf0",
    graph_axis_text="#6e6e73",
    graph_reference="#3a3a3c",
    graph_series=(AVANS_RED, "#2f5f8f", "#1a8270", "#7a4fb5", "#9c6b2e", "#4a5d70"),
    selection_background="#f4d8d5",
)

DARK_COLORS = ColorTokens(
    background="#1c1c1e",
    surface="#2c2c2e",
    surface_secondary="#242426",
    surface_tertiary="#3a3a3c",
    border="#48484a",
    separator="#3a3a3c",
    text_primary="#f5f5f7",
    text_secondary="#aeaeb2",
    text_tertiary="#8e8e93",
    text_on_accent="#ffffff",
    accent="#e04a3f",
    accent_hover="#ea6a60",
    accent_subtle="#45201d",
    input_background="#1c1c1e",
    input_text="#f5f5f7",
    input_border="#545458",
    input_disabled_background="#2a2a2c",
    normal="#5fd27f",
    normal_background="#173a24",
    normal_border="#2c5e3b",
    warning="#ffc35c",
    warning_background="#3d2f12",
    warning_border="#6b5222",
    alarm="#ffffff",
    alarm_background="#d0262f",
    alarm_border="#d0262f",
    alarm_text="#ff6b6b",
    inactive="#aeaeb2",
    inactive_background="#323234",
    inactive_border="#48484a",
    lamp_green="#32d74b",
    lamp_yellow="#ffd60a",
    lamp_red="#ff453a",
    lamp_off="#48484a",
    lamp_unknown="#8e8e93",
    graph_background="#2c2c2e",
    graph_grid="#3a3a3c",
    graph_axis_text="#aeaeb2",
    graph_reference="#d1d1d6",
    graph_series=("#e04a3f", "#6fa8dc", "#40c8b0", "#b48cf2", "#d6a461", "#9fb3c8"),
    selection_background="#5a2a26",
)


@dataclass(frozen=True)
class Typography:
    """Font sizes in px and weights (CSS scale). 11 px is the smallest permitted size."""

    family_candidates: tuple[str, ...] = (
        "SF Pro Text",
        "Segoe UI Variable Text",
        "Segoe UI",
        "Inter",
        "Helvetica Neue",
        "Cantarell",
        "DejaVu Sans",
        "Arial",
    )
    monospace_candidates: tuple[str, ...] = ("SF Mono", "Cascadia Mono", "Consolas", "DejaVu Sans Mono", "Courier New")
    caption_px: int = 11  # Field captions, table headers, badges.
    footnote_px: int = 12  # Hints and secondary explanations.
    body_px: int = 13  # Default text and controls.
    callout_px: int = 14  # Operator numeric inputs.
    headline_px: int = 15  # Card titles.
    title3_px: int = 17  # Inspector title.
    title2_px: int = 20  # Prominent values (secondary metrics).
    title1_px: int = 26  # Page title.
    metric_px: int = 34  # Primary live measurement values.
    graph_px: int = 11  # Axis labels in painted graphs.
    weight_regular: int = 400
    weight_medium: int = 500
    weight_semibold: int = 600
    weight_bold: int = 700


@dataclass(frozen=True)
class Spacing:
    """4 px grid. Layout margins and spacings use only these values."""

    xxs: int = 2
    xs: int = 4
    sm: int = 8
    md: int = 12
    lg: int = 16
    xl: int = 20
    xxl: int = 24
    xxxl: int = 32


@dataclass(frozen=True)
class Radii:
    small: int = 6  # Buttons, inputs, badges.
    medium: int = 10  # Cards, panels, tables.
    large: int = 14  # Empty states.


@dataclass(frozen=True)
class Dimensions:
    """Fixed widget dimensions in px."""

    control_height: int = 32
    control_height_large: int = 38
    navigation_width: int = 220
    navigation_min_width: int = 196
    inspector_width: int = 360
    inspector_min_width: int = 288
    toolbar_height: int = 52
    icon_small: int = 16
    icon_medium: int = 20
    lamp_dot_px: int = 14
    graph_margin_left: int = 56
    graph_margin_right: int = 16
    graph_margin_top: int = 12
    graph_margin_bottom: int = 30
    splitter_handle: int = 6
    resize_grip_height: int = 10


@dataclass(frozen=True)
class Timing:
    """Refresh and animation intervals in ms. Changing these changes CPU load."""

    status_poll_ms: int = 100  # Backend /api/status poll (unchanged acquisition behaviour).
    indicator_tick_ms: int = 150  # Status-feed freshness check.
    clock_tick_ms: int = 1000
    status_stale_s: float = 2.0  # Status feed older than this is treated as unavailable.


@dataclass(frozen=True)
class GraphStyle:
    line_width_primary: float = 2.2
    line_width_secondary: float = 1.6
    line_width_grid: float = 1.0
    marker_radius: float = 3.5
    grid_divisions: int = 4


@dataclass(frozen=True)
class Theme:
    mode: ThemeMode
    colors: ColorTokens
    typography: Typography = Typography()
    spacing: Spacing = Spacing()
    radii: Radii = Radii()
    dimensions: Dimensions = Dimensions()
    timing: Timing = Timing()
    graph: GraphStyle = GraphStyle()

    def tone_color(self, tone: Tone) -> str:
        return getattr(self.colors, tone.value)


THEMES = {
    ThemeMode.LIGHT: Theme(ThemeMode.LIGHT, LIGHT_COLORS),
    ThemeMode.DARK: Theme(ThemeMode.DARK, DARK_COLORS),
}

_active_theme = THEMES[ThemeMode.LIGHT]
_font_family: str | None = None
_monospace_family: str | None = None


def current() -> Theme:
    """Active theme. Read by painted widgets on every paint; only changed in the GUI thread."""
    return _active_theme


def set_current(mode: ThemeMode) -> Theme:
    global _active_theme
    _active_theme = THEMES[ThemeMode(mode)]
    return _active_theme


def _first_available(candidates: tuple[str, ...]) -> str:
    available = set(QFontDatabase.families())
    return next((family for family in candidates if family in available), candidates[-1])


def font_family() -> str:
    """First installed family from the preferred list; requires a QApplication."""
    global _font_family
    if _font_family is None:
        _font_family = _first_available(current().typography.family_candidates)
    return _font_family


def monospace_family() -> str:
    global _monospace_family
    if _monospace_family is None:
        _monospace_family = _first_available(current().typography.monospace_candidates)
    return _monospace_family


def palette(theme: Theme) -> QPalette:
    """Explicit palette, so that the operating-system light/dark palette never leaks in."""
    c = theme.colors
    result = QPalette()
    for role, color in (
        (QPalette.ColorRole.Window, c.background),
        (QPalette.ColorRole.WindowText, c.text_primary),
        (QPalette.ColorRole.Base, c.surface),
        (QPalette.ColorRole.AlternateBase, c.background),
        (QPalette.ColorRole.Text, c.text_primary),
        (QPalette.ColorRole.Button, c.surface),
        (QPalette.ColorRole.ButtonText, c.text_primary),
        (QPalette.ColorRole.PlaceholderText, c.text_tertiary),
        (QPalette.ColorRole.Highlight, c.selection_background),
        (QPalette.ColorRole.HighlightedText, c.text_primary),
        (QPalette.ColorRole.ToolTipBase, c.surface),
        (QPalette.ColorRole.ToolTipText, c.text_primary),
        (QPalette.ColorRole.Link, c.accent),
    ):
        result.setColor(role, QColor(color))
    for role in (QPalette.ColorRole.Text, QPalette.ColorRole.WindowText, QPalette.ColorRole.ButtonText):
        result.setColor(QPalette.ColorGroup.Disabled, role, QColor(c.text_tertiary))
    return result


def surface_palette(widget: QWidget, theme: Theme) -> None:
    """Paint a scroll viewport or tab page with the workspace colours."""
    c = theme.colors
    widget_palette = widget.palette()
    widget_palette.setColor(QPalette.ColorRole.Window, QColor(c.background))
    widget_palette.setColor(QPalette.ColorRole.Base, QColor(c.surface))
    widget_palette.setColor(QPalette.ColorRole.WindowText, QColor(c.text_primary))
    widget_palette.setColor(QPalette.ColorRole.Text, QColor(c.text_primary))
    widget.setPalette(widget_palette)


def input_stylesheet(theme: Theme) -> str:
    """Local stylesheet for operator numeric inputs.

    A widget-level stylesheet wins over an inherited palette, so these fields stay
    readable even if a parent or the operating system applies a dark palette.
    """
    c, t, r, s = theme.colors, theme.typography, theme.radii, theme.spacing
    return (
        "QLineEdit#operatorNumericInput {"
        f" background-color: {c.input_background}; color: {c.input_text};"
        f" border: 1px solid {c.input_border}; border-radius: {r.small}px;"
        f" padding: {s.xs + 2}px {s.sm + 2}px; font-size: {t.callout_px}px;"
        f" selection-background-color: {c.selection_background}; selection-color: {c.input_text};"
        "}"
        f"QLineEdit#operatorNumericInput:focus {{ border: 2px solid {c.accent}; padding: {s.xs + 1}px {s.sm + 1}px; }}"
        f"QLineEdit#operatorNumericInput:disabled {{ background-color: {c.input_disabled_background};"
        f" color: {c.text_tertiary}; }}"
    )


def stylesheet(theme: Theme) -> str:
    """The single application stylesheet. Roles are object names or the ``tone`` property."""
    c, t, s, r, d = theme.colors, theme.typography, theme.spacing, theme.radii, theme.dimensions
    family = font_family()
    icons = ICON_DIRECTORY.as_posix()
    tones = "\n".join(
        f"""
        QLabel#statusBadge[tone="{tone.value}"] {{
            color:{getattr(c, tone.value)}; background:{getattr(c, tone.value + '_background')};
            border:1px solid {getattr(c, tone.value + '_border')}; }}
        QFrame#notice[tone="{tone.value}"] {{
            background:{getattr(c, tone.value + '_background')};
            border:1px solid {getattr(c, tone.value + '_border')}; }}
        QFrame#notice[tone="{tone.value}"] QLabel {{ color:{getattr(c, tone.value)}; background:transparent; }}
        QLabel#statusValue[tone="{tone.value}"] {{
            color:{c.alarm_text if tone is Tone.ALARM else getattr(c, tone.value)}; }}
        """
        for tone in Tone
    )
    return f"""
    QWidget {{ color:{c.text_primary}; font-family:"{family}"; font-size:{t.body_px}px; }}
    QMainWindow, #center, #workspace {{ background:{c.background}; }}
    QWidget[workspaceSurface="true"], #overviewScroll, #overviewContent {{ background:{c.background};
        color:{c.text_primary}; }}
    QToolTip {{ background:{c.surface}; color:{c.text_primary}; border:1px solid {c.border};
        padding:{s.xs}px {s.sm}px; }}

    /* Window structure */
    #workspaceSplitter::handle {{ background:{c.separator}; }}
    #workspaceSplitter::handle:hover {{ background:{c.accent}; }}
    #verticalResizeHandle {{ background:{c.surface_tertiary}; border-radius:{r.small // 2}px; }}
    #verticalResizeHandle:hover {{ background:{c.accent}; }}
    #toolbar {{ background:{c.surface}; border-bottom:1px solid {c.separator};
        min-height:{d.toolbar_height}px; max-height:{d.toolbar_height}px; }}
    #navigation {{ background:{c.surface_secondary}; border-right:1px solid {c.separator}; }}
    #brandBlock {{ background:{c.accent}; border-radius:{r.medium}px; }}
    #brandBlock QLabel {{ color:{c.text_on_accent}; background:transparent; }}
    #inspector, #inspectorScroll {{ background:{c.surface_secondary}; border:0; }}
    #inspector {{ border-left:1px solid {c.separator}; }}

    /* Typography roles */
    #pageTitle {{ font-size:{t.title1_px}px; font-weight:{t.weight_bold}; }}
    #pageSubtitle, #secondaryText {{ color:{c.text_secondary}; font-size:{t.footnote_px + 1}px; }}
    #sectionTitle {{ font-size:{t.headline_px}px; font-weight:{t.weight_semibold}; }}
    #inspectorTitle {{ font-size:{t.title3_px}px; font-weight:{t.weight_bold}; }}
    #fieldLabel {{ color:{c.text_secondary}; font-size:{t.caption_px}px; font-weight:{t.weight_medium}; }}
    #footnote {{ color:{c.text_tertiary}; font-size:{t.footnote_px}px; }}
    #brandTitle {{ color:{c.text_primary}; font-size:{t.footnote_px}px; font-weight:{t.weight_semibold}; }}
    #brandSubtitle, #facilityLabel {{ color:{c.text_tertiary}; font-size:{t.caption_px}px; }}
    #navSection {{ color:{c.text_tertiary}; font-size:{t.caption_px}px; font-weight:{t.weight_semibold};
        padding:{s.sm}px {s.sm + 2}px {s.xs}px; }}
    #footer {{ color:{c.text_tertiary}; font-size:{t.caption_px}px; padding-top:{s.xs}px; }}
    #metricValue {{ font-size:{t.metric_px}px; font-weight:{t.weight_semibold}; }}
    #metricValue[stale="true"], #valueMedium[stale="true"] {{ color:{c.text_tertiary}; }}
    #metricUnit {{ color:{c.text_secondary}; font-size:{t.headline_px}px; }}
    #valueMedium {{ font-size:{t.title2_px}px; font-weight:{t.weight_semibold}; }}
    #valueSmall {{ font-size:{t.callout_px}px; font-weight:{t.weight_semibold}; }}
    #toolbarText {{ color:{c.text_secondary}; font-size:{t.footnote_px}px; }}
    #clock {{ color:{c.text_secondary}; font-size:{t.footnote_px}px; font-family:"{monospace_family()}"; }}
    #machineStateLabel {{ font-size:{t.footnote_px}px; font-weight:{t.weight_bold}; }}
    #codeText {{ font-family:"{monospace_family()}"; font-size:{t.footnote_px}px; color:{c.text_secondary}; }}
    #validationMessage {{ color:{c.alarm_text}; font-size:{t.footnote_px}px; font-weight:{t.weight_medium}; }}

    /* Containers */
    #card {{ background:{c.surface}; border:1px solid {c.separator}; border-radius:{r.medium}px; }}
    #inset {{ background:{c.surface}; border:1px solid {c.separator}; border-radius:{r.medium}px; }}
    #section {{ background:transparent; border:0; border-top:1px solid {c.separator}; }}
    #divider {{ background:transparent; border:0; border-top:1px solid {c.separator}; }}
    #notice {{ border-radius:{r.small}px; }}
    QDialog#preRunSafetyDialog {{ background:{c.surface}; }}
    #emptyState {{ background:{c.surface}; border:1px dashed {c.border}; border-radius:{r.large}px; }}
    #emptyStateIcon {{ color:{c.text_tertiary}; background:{c.surface_secondary}; border-radius:{r.medium}px;
        font-size:{t.footnote_px}px; font-weight:{t.weight_bold}; padding:0 {s.sm + 2}px; }}
    #emptyStateTitle {{ font-size:{t.title3_px}px; font-weight:{t.weight_semibold}; }}
    #emptyStateMessage {{ color:{c.text_secondary}; font-size:{t.callout_px}px; }}
    #emptyStateDetail {{ color:{c.text_tertiary}; font-size:{t.footnote_px}px; }}
    #eventScroll, #eventList {{ background:transparent; border:0; }}
    #eventEntry {{ background:transparent; border:0; border-left:2px solid {c.border}; }}
    #eventTime {{ color:{c.text_tertiary}; font-size:{t.caption_px}px; font-family:"{monospace_family()}"; }}
    #eventMessage {{ color:{c.text_secondary}; font-size:{t.footnote_px}px; }}
    #legendSwatch {{ border-radius:1px; }}

    /* Status */
    QLabel#statusBadge {{ border-radius:{r.small}px; padding:{s.xxs + 1}px {s.sm}px;
        font-size:{t.caption_px}px; font-weight:{t.weight_semibold}; }}
    {tones}

    /* Buttons */
    QPushButton {{ background:{c.surface}; color:{c.text_primary}; border:1px solid {c.border};
        border-radius:{r.small}px; padding:{s.xs + 2}px {s.md}px; min-height:{d.control_height - 14}px;
        font-weight:{t.weight_medium}; }}
    QPushButton:hover {{ background:{c.surface_secondary}; }}
    QPushButton:pressed {{ background:{c.surface_tertiary}; }}
    QPushButton:focus {{ border-color:{c.accent}; }}
    QPushButton:disabled {{ color:{c.text_tertiary}; background:{c.input_disabled_background};
        border-color:{c.separator}; }}
    QPushButton#primaryButton, QPushButton[emphasis="primary"] {{ background:{c.accent}; border-color:{c.accent};
        color:{c.text_on_accent}; font-weight:{t.weight_semibold}; }}
    QPushButton#primaryButton:hover, QPushButton[emphasis="primary"]:hover {{ background:{c.accent_hover};
        border-color:{c.accent_hover}; }}
    QPushButton#primaryButton:disabled, QPushButton[emphasis="primary"]:disabled {{ background:{c.surface_tertiary};
        border-color:{c.surface_tertiary}; color:{c.text_tertiary}; }}
    QPushButton#plainButton {{ background:transparent; border-color:transparent; color:{c.accent}; }}
    QPushButton#plainButton:hover {{ background:{c.accent_subtle}; }}
    QPushButton#disclosureButton {{ background:transparent; border:0; border-radius:{r.small}px; text-align:left;
        padding:{s.xs + 2}px {s.sm}px; font-weight:{t.weight_semibold}; }}
    QPushButton#disclosureButton:hover {{ background:{c.surface_secondary}; }}
    QPushButton#navButton {{ background:transparent; color:{c.text_primary}; border:0; border-radius:{r.small}px;
        text-align:left; padding:{s.sm}px {s.sm + 2}px; font-weight:{t.weight_medium}; }}
    QPushButton#navButton:hover {{ background:{c.surface_tertiary}; }}
    QPushButton#navButton:checked {{ background:{c.accent_subtle}; color:{c.accent}; font-weight:{t.weight_semibold}; }}
    QPushButton#exitButton {{ background:transparent; border:1px solid {c.border}; text-align:left;
        padding:{s.sm}px {s.sm + 2}px; color:{c.text_secondary}; }}
    QPushButton#exitButton:hover {{ background:{c.surface_tertiary}; color:{c.text_primary}; }}

    /* Inputs */
    QLineEdit, QComboBox, QPlainTextEdit, QSpinBox, QDoubleSpinBox, QListWidget {{
        background:{c.input_background}; color:{c.input_text}; border:1px solid {c.input_border};
        border-radius:{r.small}px; padding:{s.xs + 1}px {s.sm}px;
        selection-background-color:{c.selection_background}; selection-color:{c.input_text}; }}
    QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox {{ min-height:{d.control_height - 12}px; }}
    QLineEdit:focus, QComboBox:focus, QPlainTextEdit:focus, QSpinBox:focus, QDoubleSpinBox:focus {{
        border:1px solid {c.accent}; }}
    QLineEdit:disabled, QComboBox:disabled, QSpinBox:disabled, QDoubleSpinBox:disabled {{
        background:{c.input_disabled_background}; color:{c.text_tertiary}; }}
    QComboBox QAbstractItemView {{ background:{c.surface}; color:{c.text_primary}; border:1px solid {c.border};
        selection-background-color:{c.selection_background}; selection-color:{c.text_primary}; }}
    QComboBox {{ padding-right:{s.xxl}px; }}
    QComboBox::drop-down {{ subcontrol-origin:padding; subcontrol-position:center right; width:{s.xxl}px; border:0; }}
    QComboBox::down-arrow {{ image:url({icons}/chevron-down.svg); width:10px; height:10px; }}
    QSpinBox, QDoubleSpinBox {{ padding-right:{s.xl}px; }}
    QSpinBox::up-button, QDoubleSpinBox::up-button {{ subcontrol-origin:border; subcontrol-position:top right;
        width:{s.xl}px; border:0; }}
    QSpinBox::down-button, QDoubleSpinBox::down-button {{ subcontrol-origin:border; subcontrol-position:bottom right;
        width:{s.xl}px; border:0; }}
    QSpinBox::up-arrow, QDoubleSpinBox::up-arrow {{ image:url({icons}/chevron-up.svg); width:8px; height:8px; }}
    QSpinBox::down-arrow, QDoubleSpinBox::down-arrow {{ image:url({icons}/chevron-down.svg); width:8px; height:8px; }}
    QCheckBox {{ background:transparent; spacing:{s.sm}px; }}

    /* Tables and trees */
    QTableWidget, QTreeWidget {{ background:{c.surface}; alternate-background-color:{c.background};
        color:{c.text_primary}; border:1px solid {c.separator}; border-radius:{r.small}px;
        gridline-color:{c.separator}; selection-background-color:{c.selection_background};
        selection-color:{c.text_primary}; }}
    QHeaderView::section {{ background:{c.surface_secondary}; color:{c.text_secondary}; border:0;
        border-bottom:1px solid {c.separator}; padding:{s.xs + 2}px {s.sm}px; font-size:{t.caption_px}px;
        font-weight:{t.weight_semibold}; }}
    QTreeWidget::item {{ padding:{s.xxs + 1}px {s.xxs}px; }}
    #diagnosticsPanel {{ background:{c.surface}; border:1px solid {c.separator}; border-radius:{r.medium}px; }}
    #diagnosticsTree {{ border:0; font-size:{t.footnote_px}px; }}
    #diagnosticsSummary {{ color:{c.text_secondary}; font-size:{t.footnote_px}px; }}

    /* Tabs: segmented control */
    QTabWidget::pane {{ border:0; background:{c.background}; top:-1px; }}
    QTabWidget::tab-bar {{ left:0; }}
    QTabBar::tab {{ background:{c.surface_tertiary}; color:{c.text_primary}; padding:{s.xs + 2}px {s.lg}px;
        margin-right:1px; border:0; }}
    QTabBar::tab:first {{ border-top-left-radius:{r.small}px; border-bottom-left-radius:{r.small}px; }}
    QTabBar::tab:last {{ border-top-right-radius:{r.small}px; border-bottom-right-radius:{r.small}px; }}
    QTabBar::tab:selected {{ background:{c.surface}; color:{c.text_primary}; font-weight:{t.weight_semibold};
        border:1px solid {c.border}; }}
    QTabBar::tab:hover:!selected {{ background:{c.separator}; }}

    /* Progress and scroll bars */
    QProgressBar {{ background:{c.surface_tertiary}; border:0; border-radius:{s.xs}px; max-height:{s.sm}px;
        text-align:center; color:transparent; }}
    QProgressBar::chunk {{ background:{c.accent}; border-radius:{s.xs}px; }}
    QScrollArea {{ border:0; }}
    QScrollBar:vertical {{ background:transparent; width:10px; margin:2px; }}
    QScrollBar:horizontal {{ background:transparent; height:10px; margin:2px; }}
    QScrollBar::handle:vertical, QScrollBar::handle:horizontal {{ background:{c.border}; border-radius:3px; }}
    QScrollBar::handle:vertical {{ min-height:28px; }}
    QScrollBar::handle:horizontal {{ min-width:28px; }}
    QScrollBar::handle:hover {{ background:{c.text_tertiary}; }}
    QScrollBar::add-line, QScrollBar::sub-line {{ width:0; height:0; }}
    QScrollBar::add-page, QScrollBar::sub-page {{ background:transparent; }}
    """
