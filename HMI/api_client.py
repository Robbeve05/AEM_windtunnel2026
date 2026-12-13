"""Asynchronous HTTP access from the native HMI to the local FastAPI backend.

All backend communication of the Qt interface goes through ``ApiClient``. It uses
QNetworkAccessManager, which runs in the Qt event loop without blocking the GUI
thread: callbacks are invoked in the GUI thread when a reply finishes, so they may
update widgets directly. No extra threads are created.
"""

from __future__ import annotations

import json
from collections.abc import Callable
from typing import Any

from PySide6.QtCore import QIODevice, QObject, QSaveFile, QUrl
from PySide6.QtNetwork import QNetworkAccessManager, QNetworkReply, QNetworkRequest

# The backend binds to localhost only (CODING_STANDARD.md section 15).
BACKEND_API_URL = "http://127.0.0.1:8000/api/"
HTTP_ERROR_STATUS = 400

ResponseCallback = Callable[[Any, str | None], None]
DownloadCallback = Callable[[str | None], None]


def api_url(path: str) -> QUrl:
    return QUrl(BACKEND_API_URL + path)


def _reply_error(reply: QNetworkReply, data: Any = None) -> str | None:
    """Error text for a finished reply, preferring the backend's ``detail`` message."""
    status = reply.attribute(QNetworkRequest.Attribute.HttpStatusCodeAttribute)
    detail = data.get("detail") if isinstance(data, dict) else None
    if reply.error() != QNetworkReply.NetworkError.NoError:
        return str(detail or reply.errorString())
    if status and int(status) >= HTTP_ERROR_STATUS:
        return str(detail or f"Server returned HTTP {int(status)}")
    return None


class ApiClient(QObject):
    def __init__(self, parent: QObject | None = None):
        super().__init__(parent)
        self.network = QNetworkAccessManager(self)

    def request(self, path: str, body: Any = None, callback: ResponseCallback | None = None) -> None:
        """GET when ``body`` is None, otherwise POST it as JSON. ``callback(data, error)``."""
        request = QNetworkRequest(api_url(path))
        if body is None:
            reply = self.network.get(request)
        else:
            request.setHeader(QNetworkRequest.KnownHeaders.ContentTypeHeader, "application/json")
            reply = self.network.post(request, json.dumps(body).encode("utf-8"))

        def finished() -> None:
            raw = bytes(reply.readAll())
            try:
                data = json.loads(raw.decode("utf-8")) if raw else {}
            except (UnicodeDecodeError, json.JSONDecodeError):
                data = {}
            error = _reply_error(reply, data)
            reply.deleteLater()
            if callback:
                callback(data, error)

        reply.finished.connect(finished)

    def download(self, path: str, destination: str, callback: DownloadCallback) -> None:
        """Stream a backend file to ``destination`` atomically. ``callback(error)``."""
        save_file = QSaveFile(destination)
        if not save_file.open(QIODevice.OpenModeFlag.WriteOnly):
            callback(f"Cannot open destination: {save_file.errorString()}")
            return
        reply = self.network.get(QNetworkRequest(api_url(path)))
        write_error: list[str] = []

        def write_pending_data() -> None:
            data = reply.readAll()
            if data.size() and save_file.write(data) != data.size():
                write_error.append(save_file.errorString())

        def finished() -> None:
            write_pending_data()
            error = _reply_error(reply) or (write_error[0] if write_error else None)
            reply.deleteLater()
            if error:
                save_file.cancelWriting()
                callback(error)
            elif not save_file.commit():
                callback(save_file.errorString())
            else:
                callback(None)

        reply.readyRead.connect(write_pending_data)
        reply.finished.connect(finished)
