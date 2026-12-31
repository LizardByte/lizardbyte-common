"""Standard logging policy built on Python's logging handlers.

Use ordinary named loggers, filters, QueueHandler/QueueListener, MemoryHandler,
and third-party handlers. This module never changes the process-wide root logger.
See docs/logging.md for the cross-language format and rotation contract.
"""

from datetime import datetime, UTC
import logging
from logging.handlers import RotatingFileHandler
from pathlib import Path
import stat
import sys

TRACE = 5
MAX_BYTES = 10 * 1024 * 1024
BACKUP_COUNT = 5
_LABELS = ((50, 'CRITICAL'), (40, 'ERROR'), (30, 'WARN'), (20, 'INFO'), (10, 'DEBUG'), (0, 'TRACE'))
_COLORS = {'TRACE': '35', 'DEBUG': '34', 'INFO': '32', 'WARN': '33', 'ERROR': '31', 'CRITICAL': '91'}


def source_path(file: str, project_root: str) -> str:
    """Keep source paths relative to the consumer root, with portable separators.

    Paths outside the supplied root stay absolute. Relative compiler paths stay
    relative. Windows drive paths are compared case-insensitively on every OS.
    """
    file = file.replace('\\', '/').rstrip('/') or '/'
    root = str(project_root).replace('\\', '/').rstrip('/')
    while file.startswith('./'):
        file = file[2:]
    prefix = root + '/'
    comparable_file, comparable_prefix = file, prefix
    if len(root) > 1 and root[1] == ':':
        comparable_file, comparable_prefix = file.lower(), prefix.lower()
    if project_root and comparable_file.startswith(comparable_prefix):
        file = file[len(prefix):]
    return file if file != '/' else 'unknown'


def _escape(text: str, field: bool = False) -> str:
    return ''.join(f'\\x{ord(c):02x}' if ord(c) < 32 or ord(c) == 127 or (field and c in '[]') else c for c in text)


def _path_mode(path: Path) -> int:
    try:
        return path.lstat().st_mode
    except FileNotFoundError:
        return 0


def _regular_file_exists(path: Path) -> bool:
    mode = _path_mode(path)
    if mode and not stat.S_ISREG(mode):
        raise OSError(f'Expected a regular log rotation file: {path}')
    return bool(mode)


def _move_to_empty_slot(source: Path, destination: Path):
    if _path_mode(destination):
        raise FileExistsError(f'Log rotation destination is occupied: {destination}')
    source.rename(destination)


class Formatter(logging.Formatter):
    """UTC milliseconds, severity, logger name, producer thread, optional source, and message.

    Literal secrets are removed from formatted text, including tracebacks and
    metadata. This does not mutate LogRecords used by other handlers.
    """

    def __init__(self, project_root: str = '', *, color: bool = False, secrets=()):
        super().__init__()
        self.project_root = str(project_root)
        self.color = color
        self.secrets = sorted((secret for secret in secrets if secret), key=len, reverse=True)

    def _redact(self, text: str) -> str:
        for secret in self.secrets:
            text = text.replace(secret, '***')
        return text

    def _thread(self, record: logging.LogRecord) -> str:
        thread = str(record.thread or '?')
        if record.threadName:
            thread += ':' + _escape(self._redact(record.threadName), True)
        return f'[thread={thread}]'

    def _location(self, record: logging.LogRecord) -> str:
        path = source_path(record.pathname, self.project_root)
        if path != 'unknown' and record.lineno > 0:
            return f' [{_escape(self._redact(path), True)}:{record.lineno}]'
        return ' [external]' if getattr(record, 'lizardbyte_external', False) else ''

    def format(self, record: logging.LogRecord) -> str:
        """Format without a terminal newline, as expected by logging.Handler."""
        timestamp = datetime.fromtimestamp(record.created, UTC).isoformat(timespec='milliseconds')
        timestamp = timestamp.replace('+00:00', 'Z')
        label = next(label for minimum, label in _LABELS if record.levelno >= minimum)
        category = _escape(self._redact(record.name or 'app'), True)
        prefix = f'{timestamp} [{label}] [{category}] {self._thread(record)}{self._location(record)} '
        message = record.getMessage()
        if record.exc_info:
            message += '\n' + self.formatException(record.exc_info)
        elif record.exc_text:
            message += '\n' + record.exc_text
        if record.stack_info:
            message += '\n' + self.formatStack(record.stack_info)
        message = self._redact(message).replace('\r\n', '\n').replace('\r', '\n')
        result = '\n'.join(prefix + _escape(line) for line in message.split('\n'))
        if self.color:
            start = len(timestamp) + 2
            result = result[:start] + f'\x1b[{_COLORS[label]}m' + label + '\x1b[0m' + result[start + len(label):]
        return result


def console_handler(project_root: str = '', *, level: int = logging.INFO, stream=None, color: bool | None = None,
                    secrets=()) -> logging.StreamHandler:
    """Create a stdout handler; automatic color uses the stream's isatty().

    Windows callers must enable ANSI terminal processing before forcing color.
    Streams remain owned by the caller. No global logger is reconfigured.
    """
    stream = sys.stdout if stream is None else stream
    handler = logging.StreamHandler(stream)
    handler.setLevel(level)
    use_color = bool(getattr(stream, 'isatty', lambda: False)()) if color is None else color
    handler.setFormatter(Formatter(project_root, color=use_color, secrets=secrets))
    return handler


class RollingFileHandler(RotatingFileHandler):
    """Recoverable rotation with UTF-8 byte accounting and spdlog-compatible names.

    app.log becomes app.1.log through app.5.log. One handler/listener must own a
    path; share that handler between named loggers. Complete oversized records
    stay intact. Existing files are appended to after restart.
    """

    def __init__(self, filename, project_root: str = '', *, level: int = logging.INFO,
                 max_bytes: int = MAX_BYTES, backup_count: int = BACKUP_COUNT, secrets=()):
        if max_bytes <= 0 or not 1 <= backup_count <= 200000:
            raise ValueError('Positive logging limits and at most 200000 backups are required')
        path = Path(filename).absolute()
        path.parent.mkdir(parents=True, exist_ok=True)
        super().__init__(path, maxBytes=max_bytes, backupCount=backup_count, encoding='utf-8', delay=True)
        self.setLevel(level)
        self.setFormatter(Formatter(project_root, secrets=secrets))
        self.namer = self._backup_name
        self.stream = self._open()

    @staticmethod
    def _backup_name(default_name: str) -> str:
        base, index = default_name.rsplit('.', 1)
        path = Path(base)
        return str(path.with_name(f'{path.stem}.{index}{path.suffix}'))

    def _open(self):
        self._finish_rotation()
        # Native FileHandler otherwise translates LF to CRLF on Windows.
        return open(self.baseFilename, self.mode, encoding=self.encoding, errors=self.errors, newline='\n')

    def _backup_path(self, index: int) -> Path:
        return Path(self.rotation_filename(f'{self.baseFilename}.{index}'))

    def _rotation_path(self) -> Path:
        return Path(f'{self.baseFilename}.rotation')

    def doRollover(self):
        """Stage the active file before moving any numbered backups."""
        _regular_file_exists(Path(self.baseFilename))
        for index in range(1, self.backupCount + 1):
            _regular_file_exists(self._backup_path(index))
        self.stream.close()
        self.stream = None
        stage = self._rotation_path()
        stage.mkdir()
        Path(self.baseFilename).rename(stage / '0')
        self.stream = self._open()

    def _finish_rotation(self):
        stage = self._rotation_path()
        mode = _path_mode(stage)
        if not mode:
            return
        if not stat.S_ISDIR(mode):
            raise OSError(f'Expected a log rotation directory: {stage}')

        # An existing active log permits only an empty staging directory.
        if not _path_mode(Path(self.baseFilename)):
            self._stage_backups(stage)
            self._publish_backups(stage)
        stage.rmdir()

    def _stage_backups(self, stage: Path):
        active = stage / '0'
        if _regular_file_exists(active):
            for index in range(1, self.backupCount + 1):
                backup = self._backup_path(index)
                if _regular_file_exists(backup):
                    _move_to_empty_slot(backup, stage / str(index))
            # Once ready exists, the numbered slots are outputs, never inputs.
            _move_to_empty_slot(active, stage / 'ready')

    def _publish_backups(self, stage: Path):
        ready = stage / 'ready'
        if _regular_file_exists(ready):
            for index in range(1, self.backupCount):
                previous = stage / str(index)
                if _regular_file_exists(previous):
                    _move_to_empty_slot(previous, self._backup_path(index + 1))
            expired = stage / str(self.backupCount)
            if _regular_file_exists(expired):
                expired.unlink()
            _move_to_empty_slot(ready, self._backup_path(1))

    def shouldRollover(self, record: logging.LogRecord) -> bool:
        """Rotate before an incoming record would exceed the byte limit."""
        if self.stream is None:
            self.stream = self._open()
        self.stream.flush()
        size = Path(self.baseFilename).stat().st_size
        incoming = len((self.format(record) + self.terminator).encode('utf-8'))
        return size > 0 and size + incoming > self.maxBytes


class CallbackHandler(logging.Handler):
    """Send standard, redacted text to a caller-provided transport or queue.

    The callback gets one complete record including LF. Handler locking
    serializes callbacks. Use QueueHandler/QueueListener for slow network I/O.
    Delivery, retries, authentication, and destination limits belong to the app.
    """

    def __init__(self, callback, project_root: str = '', *, level: int = logging.WARNING, secrets=()):
        super().__init__(level)
        self.callback = callback
        self.setFormatter(Formatter(project_root, secrets=secrets))

    def emit(self, record: logging.LogRecord):
        """Report transport errors through the standard logging error handler."""
        try:
            self.callback(self.format(record) + '\n')
        except Exception:
            self.handleError(record)
