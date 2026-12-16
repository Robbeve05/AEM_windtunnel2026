"""Operator pre-run safety confirmation shown before the first setpoint of a READY period.

This dialog is an administrative check for the operator. It does not replace the
physical safety chain (E-stop, door interlocks, physical START) and it never
drives an output: it only decides whether the HMI sends the setpoint request.
"""

from __future__ import annotations

from PySide6.QtCore import Qt
from PySide6.QtWidgets import QCheckBox, QDialog, QHBoxLayout, QPushButton, QVBoxLayout, QWidget

import theme
from native_components import Notice, text_label
from theme import Tone

# Short label: QCheckBox does not wrap, so the inspected items are listed separately.
PRE_RUN_CONFIRMATION = "I inspected the tunnel and it is safe to run."
PRE_RUN_SCOPE = (
    "Model secured · test section clear and closed · nobody in the hazard zone · emergency stop within reach."
)


class PreRunSafetyDialog(QDialog):
    """Confirmation dialog; ``Confirm and apply`` is enabled only when the box is checked."""

    def __init__(self, request_summary: str, parent: QWidget | None = None):
        super().__init__(parent)
        self.setObjectName("preRunSafetyDialog")
        self.setWindowTitle("Pre-run safety check")
        self.setModal(True)
        self.setMinimumWidth(560)
        s = theme.current().spacing

        layout = QVBoxLayout(self)
        layout.setContentsMargins(s.xl, s.xl, s.xl, s.lg)
        layout.setSpacing(s.md)

        layout.addWidget(text_label("Pre-run safety check", "inspectorTitle"))
        layout.addWidget(
            text_label(
                "Inspect the tunnel yourself before the setpoint is sent to the drive; do not confirm from memory.",
                "secondaryText",
                wrap=True,
            )
        )
        layout.addWidget(
            Notice(
                "High-velocity airflow. A model or object that comes loose can be ejected "
                "downstream into the fan and cause serious injury or damage.",
                Tone.WARNING,
            )
        )

        request_row = QHBoxLayout()
        request_row.setSpacing(s.sm)
        request_row.addWidget(text_label("Requested", "fieldLabel"))
        self.request_label = text_label(request_summary, "valueSmall")
        request_row.addWidget(self.request_label, 1)
        layout.addLayout(request_row)

        layout.addWidget(text_label(PRE_RUN_SCOPE, "secondaryText", wrap=True))
        self.confirmation = QCheckBox(PRE_RUN_CONFIRMATION)
        self.confirmation.setObjectName("safetyCheck")
        self.confirmation.toggled.connect(self._update_confirm)
        layout.addWidget(self.confirmation)

        layout.addWidget(
            text_label(
                "This confirmation does not replace the physical safety system. The fan only starts "
                "after the physical START button is pressed on the machine; use the emergency stop "
                "at any sign of vibration, noise or movement of the model.",
                "footnote",
                wrap=True,
            )
        )

        buttons = QHBoxLayout()
        buttons.setSpacing(s.sm)
        buttons.addStretch(1)
        self.cancel_button = QPushButton("Cancel")
        self.cancel_button.clicked.connect(self.reject)
        self.confirm_button = QPushButton("Confirm and apply")
        self.confirm_button.setObjectName("primaryButton")
        self.confirm_button.clicked.connect(self.accept)
        buttons.addWidget(self.cancel_button)
        buttons.addWidget(self.confirm_button)
        layout.addLayout(buttons)

        # Cancel is the safe default: Enter must never confirm an unchecked box.
        self.confirm_button.setAutoDefault(False)
        self.cancel_button.setAutoDefault(True)
        self.cancel_button.setDefault(True)
        self.cancel_button.setFocus(Qt.FocusReason.OtherFocusReason)
        self._update_confirm()

    def all_checked(self) -> bool:
        return self.confirmation.isChecked()

    def _update_confirm(self) -> None:
        self.confirm_button.setEnabled(self.all_checked())

    def accept(self) -> None:
        if self.all_checked():
            super().accept()
