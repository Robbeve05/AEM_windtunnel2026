"""Reusable presentation components for the native HMI.

Components only arrange and style widgets using ``theme``. They hold no machine
state and never call the backend.
"""

from __future__ import annotations

import math

from PySide6.QtCore import QPointF, QRectF, QSize, Qt
from PySide6.QtGui import QColor, QIcon, QPainter, QPainterPath, QPen, QPixmap
from PySide6.QtWidgets import QFrame, QHBoxLayout, QLabel, QPushButton, QVBoxLayout, QWidget

import theme
from theme import Tone


def set_dynamic_property(widget: QWidget, name: str, value) -> None:
    """Set a stylesheet-relevant property and re-polish only when it changed."""
    if widget.property(name) == value:
        return
    widget.setProperty(name, value)
    widget.style().unpolish(widget)
    widget.style().polish(widget)


def text_label(text: str = "", role: str | None = None, *, wrap: bool = False) -> QLabel:
    """QLabel with a typography role (an object name defined in ``theme.stylesheet``)."""
    label = QLabel(text)
    if role:
        label.setObjectName(role)
    label.setWordWrap(wrap)
    return label


class Card(QFrame):
    """Rounded content container.

    Uses stylesheet borders, not QGraphicsDropShadowEffect: Qt graphics effects can
    stop compositing nested card contents after switching between large scrollable
    pages on Windows. Simple framed widgets render directly.
    """

    def __init__(self, parent: QWidget | None = None, role: str = "card"):
        super().__init__(parent)
        self.setObjectName(role)
        self.setFrameShape(QFrame.Shape.StyledPanel)
        self.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)


def card_layout(card: QWidget, spacing: int | None = None) -> QVBoxLayout:
    """Standard inner layout of a card: large padding, medium spacing."""
    s = theme.current().spacing
    layout = QVBoxLayout(card)
    layout.setContentsMargins(s.lg, s.lg - 2, s.lg, s.lg - 2)
    layout.setSpacing(s.sm if spacing is None else spacing)
    return layout


class DisclosureSection(QWidget):
    """A checkable header row that shows or hides secondary content."""

    def __init__(self, title: str, content: QWidget, expanded: bool = False, parent: QWidget | None = None):
        super().__init__(parent)
        self.title = title
        layout = QVBoxLayout(self)
        layout.setContentsMargins(0, 0, 0, 0)
        layout.setSpacing(theme.current().spacing.xs)
        self.toggle = QPushButton()
        self.toggle.setObjectName("disclosureButton")
        self.toggle.setCheckable(True)
        self.toggle.toggled.connect(self._toggled)
        layout.addWidget(self.toggle)
        self.content = content
        layout.addWidget(content)
        self.toggle.setChecked(expanded)
        self._toggled(expanded)

    def set_title(self, title: str) -> None:
        self.title = title
        self._toggled(self.toggle.isChecked())

    def _toggled(self, expanded: bool) -> None:
        self.content.setVisible(expanded)
        self.toggle.setText(("⌄  " if expanded else "›  ") + self.title)


class StatusBadge(QLabel):
    """Status word on a tinted background. The word carries the meaning; tone is redundant."""

    def __init__(self, text: str = "", tone: Tone = Tone.INACTIVE, parent: QWidget | None = None):
        super().__init__(text, parent)
        self.setObjectName("statusBadge")
        self.setAlignment(Qt.AlignmentFlag.AlignCenter)
        self.setProperty("tone", Tone(tone).value)

    def tone(self) -> Tone:
        return Tone(self.property("tone"))

    def set_status(self, text: str, tone: Tone) -> None:
        if self.text() != text:
            self.setText(text)
        set_dynamic_property(self, "tone", Tone(tone).value)


class Notice(QFrame):
    """Inline message box (warnings, lock reasons). Tone selects the colour set."""

    def __init__(self, text: str = "", tone: Tone = Tone.WARNING, parent: QWidget | None = None):
        super().__init__(parent)
        self.setObjectName("notice")
        self.setAttribute(Qt.WidgetAttribute.WA_StyledBackground, True)
        self.setProperty("tone", Tone(tone).value)
        s = theme.current().spacing
        layout = QVBoxLayout(self)
        layout.setContentsMargins(s.sm + 2, s.sm, s.sm + 2, s.sm)
        layout.setSpacing(0)
        self.label = text_label(text, wrap=True)
        layout.addWidget(self.label)

    def set_message(self, text: str, tone: Tone | None = None) -> None:
        if self.label.text() != text:
            self.label.setText(text)
        if tone is not None and self.property("tone") != Tone(tone).value:
            set_dynamic_property(self, "tone", Tone(tone).value)
            # The label colour depends on the parent's tone; Qt does not re-polish children.
            self.label.style().unpolish(self.label)
            self.label.style().polish(self.label)

    def text(self) -> str:
        return self.label.text()


def legend_item(text: str, color: str, *, dashed: bool = False) -> QWidget:
    """Graph legend entry: short line sample and caption."""
    widget = QWidget()
    layout = QHBoxLayout(widget)
    layout.setContentsMargins(0, 0, 0, 0)
    layout.setSpacing(theme.current().spacing.xs + 2)
    swatch = LineSwatch(color, dashed)
    layout.addWidget(swatch, 0, Qt.AlignmentFlag.AlignVCenter)
    layout.addWidget(text_label(text, "footnote"))
    return widget


class LineSwatch(QWidget):
    def __init__(self, color: str, dashed: bool = False, parent: QWidget | None = None):
        super().__init__(parent)
        self.color = color
        self.dashed = dashed
        self.setFixedSize(18, 10)

    def paintEvent(self, _event):
        painter = QPainter(self)
        painter.setRenderHint(QPainter.RenderHint.Antialiasing)
        pen = QPen(QColor(self.color), theme.current().graph.line_width_primary)
        if self.dashed:
            pen.setStyle(Qt.PenStyle.DashLine)
        pen.setCapStyle(Qt.PenCapStyle.RoundCap)
        painter.setPen(pen)
        painter.drawLine(QPointF(1, self.height() / 2), QPointF(self.width() - 1, self.height() / 2))


# Navigation icons are drawn as consistent 1.6 px line icons on a 20 px grid, so that
# they look identical on Windows and Raspberry Pi regardless of installed symbol fonts.
ICON_STROKE_PX = 1.6


def _draw_icon(painter: QPainter, kind: str, size: float) -> None:
    unit = size / 20.0
    painter.scale(unit, unit)
    if kind == "overview":
        for x, y in ((3, 3), (11, 3), (3, 11), (11, 11)):
            painter.drawRoundedRect(QRectF(x, y, 6, 6), 1.5, 1.5)
    elif kind == "raw":
        for y in (5, 10, 15):
            painter.drawLine(QPointF(7, y), QPointF(17, y))
            painter.drawPoint(QPointF(3.5, y))
    elif kind == "analysis":
        path = QPainterPath(QPointF(2, 14))
        path.cubicTo(QPointF(6, 2), QPointF(10, 2), QPointF(12, 10))
        path.cubicTo(QPointF(14, 17), QPointF(17, 15), QPointF(18, 8))
        painter.drawPath(path)
        painter.drawLine(QPointF(2, 18), QPointF(18, 18))
    elif kind == "measurements":
        painter.drawRoundedRect(QRectF(3, 3, 14, 14), 2, 2)
        painter.drawLine(QPointF(3, 8), QPointF(17, 8))
        painter.drawLine(QPointF(8, 8), QPointF(8, 17))
    elif kind == "storage":
        painter.drawRoundedRect(QRectF(3, 5, 14, 10), 2, 2)
        painter.drawLine(QPointF(3, 11), QPointF(17, 11))
        painter.drawPoint(QPointF(14, 13))
    elif kind == "settings":
        painter.drawEllipse(QPointF(10, 10), 3, 3)
        for index in range(8):
            angle = index * math.pi / 4
            painter.drawLine(
                QPointF(10 + 5.2 * math.cos(angle), 10 + 5.2 * math.sin(angle)),
                QPointF(10 + 7.5 * math.cos(angle), 10 + 7.5 * math.sin(angle)),
            )
        painter.drawEllipse(QPointF(10, 10), 5.2, 5.2)
    elif kind == "exit":
        painter.drawArc(QRectF(4, 4.5, 12, 12), 120 * 16, 300 * 16)
        painter.drawLine(QPointF(10, 2.5), QPointF(10, 9.5))


def line_icon(kind: str, *, checked_color: str | None = None) -> QIcon:
    """Theme-coloured line icon; ``checked_color`` is used for the checked state."""
    t = theme.current()
    size = t.dimensions.icon_medium
    icon = QIcon()
    states = [(t.colors.text_secondary, QIcon.State.Off)]
    if checked_color:
        states.append((checked_color, QIcon.State.On))
    for color, state in states:
        for scale in (1, 2):
            pixmap = QPixmap(QSize(size * scale, size * scale))
            pixmap.setDevicePixelRatio(scale)
            pixmap.fill(Qt.GlobalColor.transparent)
            painter = QPainter(pixmap)
            painter.setRenderHint(QPainter.RenderHint.Antialiasing)
            pen = QPen(QColor(color), ICON_STROKE_PX)
            pen.setCapStyle(Qt.PenCapStyle.RoundCap)
            pen.setJoinStyle(Qt.PenJoinStyle.RoundJoin)
            painter.setPen(pen)
            _draw_icon(painter, kind, size)
            painter.end()
            icon.addPixmap(pixmap, QIcon.Mode.Normal, state)
    return icon
