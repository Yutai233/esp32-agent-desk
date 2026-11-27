"""Privacy boundary and per-session state fold for the host bridge."""

from __future__ import annotations

import json
import re
import secrets
import threading
import time
from dataclasses import dataclass, field
from datetime import date

SHORT_TOOL_LIMIT = 1.0
WORK_HOLD = 2.0
DONE_HOLD = 5
ERROR_HOLD = 6
ACTIVE_TTL = 15 * 60
WAIT_TTL = 2 * 60 * 60
APPROVAL_CUE_INTERVAL = 5.0
APPROVAL_CUE_COUNT = 3
# The publisher normally polls every 100 ms. Never replay an old slot after
# a slow transport write, a sleeping host, or a reconnect.
APPROVAL_CUE_WINDOW = 0.5
SESSION_TTL = 3 * 60 * 60
MAX_SESSIONS = 256
MAX_PENDING = 128
MAX_UINT32 = (1 << 32) - 1
MAX_TIME = 253402300799
MAX_TOKENS = (1 << 53) - 1
MAX_BALANCE_MINOR = 99_999_999_999
TOKEN_DAYS = 7
BALANCE_SAMPLES = 16
RELAY_TTL = 12
TOKEN = re.compile(r"[0-9a-f]{32}\Z")

TOOL_LABELS = {
    "test": "运行测试",
    "command": "执行命令",
    "read": "读取文件",
    "write": "修改文件",
    "search": "搜索资料",
    "other": "运行工具",
}
OUTCOMES = frozenset(("completed", "error", "cancelled", "other"))
WAIT_LABELS = {"approval": "等待确认", "question": "等待回答"}
BASE_FIELDS = frozenset(("v", "event", "session_id", "seq"))
EVENT_FIELDS = {
    "turn_start": {"turn_id"},
    "turn_end": {"turn_id", "outcome"},
    "tool_start": {"turn_id", "id", "tool"},
    "tool_end": {"turn_id", "id"},
    "wait_start": {"id", "kind"},
    "wait_end": {"id"},
    "compact_start": {"id"},
    "compact_end": {"id"},
    "session_end": set(),
}


def _bounded_int(value, low, high):
    return type(value) is int and low <= value <= high


def _object(pairs):
    obj = {}
    for key, value in pairs:
        if key in obj:
            raise ValueError("duplicate field")
        obj[key] = value
    return obj


def _invalid_constant(_value):
    raise ValueError("invalid number")


def parse_event(body: bytes) -> dict:
    """Only the relay's versioned envelope is accepted; no raw hooks."""
    obj = json.loads(body.decode("utf-8"), object_pairs_hook=_object, parse_constant=_invalid_constant)
    if type(obj) is not dict:
        raise ValueError("event must be an object")
    event = obj.get("event")
    if event == "host_status":
        required = {"v", "event", "relay", "day", "tokens", "minor", "currency"}
        if not required <= obj.keys() <= required | {"token_history", "balance_history"} or not _bounded_int(obj["v"], 1, 1):
            raise ValueError("invalid host status")
        if type(obj["relay"]) is not str or TOKEN.fullmatch(obj["relay"]) is None:
            raise ValueError("invalid relay token")
        if not _bounded_int(obj["day"], 19700101, 99991231):
            raise ValueError("invalid local day")
        day = obj["day"]
        date(day // 10000, day // 100 % 100, day % 100)
        if obj["tokens"] is not None and not _bounded_int(obj["tokens"], 0, MAX_TOKENS):
            raise ValueError("invalid token amount")
        has_balance = _bounded_int(obj["minor"], -MAX_BALANCE_MINOR, MAX_BALANCE_MINOR) and _bounded_int(obj["currency"], 1, 2)
        if not has_balance and (obj["minor"] is not None or obj["currency"] is not None):
            raise ValueError("invalid balance amount")
        if "token_history" in obj:
            history = obj["token_history"]
            if (type(history) is not list or len(history) != TOKEN_DAYS
                    or not all(v is None or _bounded_int(v, 0, MAX_TOKENS) for v in history)
                    or history[-1] != obj["tokens"]):
                raise ValueError("invalid token history")
        if "balance_history" in obj:
            history = obj["balance_history"]
            if (not has_balance or type(history) is not list or not 2 <= len(history) <= BALANCE_SAMPLES
                    or not all(_bounded_int(v, -MAX_BALANCE_MINOR, MAX_BALANCE_MINOR) for v in history)
                    or history[-1] != obj["minor"]):
                raise ValueError("invalid balance history")
        return obj
    if type(event) is not str or event not in EVENT_FIELDS or set(obj) != BASE_FIELDS | EVENT_FIELDS[event]:
        raise ValueError("invalid event fields")
    if not _bounded_int(obj["v"], 1, 1) or not _bounded_int(obj["seq"], 1, MAX_UINT32):
        raise ValueError("invalid envelope")
    if "turn_id" in obj and not _bounded_int(obj["turn_id"], 0, MAX_UINT32):
        raise ValueError("invalid turn")
    for key in ("session_id", "id"):
        if key in obj and (type(obj[key]) is not str or TOKEN.fullmatch(obj[key]) is None):
            raise ValueError("invalid opaque token")
    for key, allowed in (("tool", TOOL_LABELS), ("outcome", OUTCOMES), ("kind", WAIT_LABELS)):
        if key in obj and (type(obj[key]) is not str or obj[key] not in allowed):
            raise ValueError("invalid event enum")
    return obj


@dataclass
class Wait:
    kind: str
    since: float
    next_cue: int | None = None


@dataclass
class Session:
    last: float
    seq: int = 0
    order: int = 0
    newest_turn: int = -1
    turn: int | None = None
    turn_since: float = 0
    terminal: str = "idle"
    terminal_since: float = 0
    tools: dict[str, tuple[str, float]] = field(default_factory=dict)
    recent_work: tuple[str, float] | None = None
    waits: dict[str, Wait] = field(default_factory=dict)
    compacts: set[str] = field(default_factory=set)
    disposed: bool = False


@dataclass(frozen=True)
class Snapshot:
    state: str
    label: str
    tool: str
    sessions: int
    dn: int
    bi: int
    ld: int
    tokens: int | None = None
    minor: int | None = None
    currency: int | None = None
    token_history: tuple[int | None, ...] = ()
    balance_history: tuple[int, ...] = ()


class Aggregator:
    """Accept ordered events for root sessions and derive a safe display snapshot."""

    def __init__(self, monotonic=time.monotonic, wall=time.time, instance_id=None, require_relay=False):
        self._clock = monotonic
        self._wall = wall
        self._lock = threading.Lock()
        self._require_relay = require_relay
        self._relay = None
        self._host_status = None
        self._host_at = float('-inf')
        self._sessions: dict[str, Session] = {}
        self._order = 0
        self._dn = 0
        self._ld = 0
        self._bi = secrets.randbelow(MAX_UINT32) + 1 if instance_id is None else instance_id

    def accept(self, body: bytes) -> None:
        event = parse_event(body)
        with self._lock:
            now = self._clock()
            if event['event'] == 'host_status':
                if self._relay is not None and (self._relay != event['relay'] or now - self._host_at >= RELAY_TTL):
                    self._sessions.clear()
                self._relay = event['relay']
                self._host_status = event
                self._host_at = now
            else:
                self._apply(event, now)

    def _expire(self, now):
        for sid, session in list(self._sessions.items()):
            if now - session.last >= SESSION_TTL:
                del self._sessions[sid]
            else:
                for ident, wait in list(session.waits.items()):
                    if now - wait.since >= WAIT_TTL:
                        del session.waits[ident]

    def _apply(self, ev, now):
        self._expire(now)
        sid, kind, seq = ev["session_id"], ev["event"], ev["seq"]
        s = self._sessions.get(sid)
        if s is not None and (seq <= s.seq or s.disposed):
            return
        if s is None:
            if kind not in ("turn_start", "wait_start", "compact_start"):
                return
            if len(self._sessions) >= MAX_SESSIONS:
                return
            s = self._sessions[sid] = Session(last=now)
        s.seq = seq
        turn = ev.get("turn_id")
        ident = ev.get("id")
        if kind == "turn_start":
            if turn <= s.newest_turn:
                return
            s.newest_turn = s.turn = turn
            s.turn_since = now
            s.terminal = "idle"
            s.tools.clear()
            s.recent_work = None
        elif kind == "turn_end":
            if s.turn != turn:
                return
            s.turn = None
            s.tools.clear()
            s.recent_work = None
            outcome = ev["outcome"]
            s.terminal = {"completed": "done", "error": "error"}.get(outcome, "idle")
            s.terminal_since = now
            if outcome == "completed":
                if self._dn == MAX_UINT32:
                    previous = self._bi
                    while self._bi == previous:
                        self._bi = secrets.randbelow(MAX_UINT32) + 1
                    self._dn = 0
                self._dn += 1
                self._ld = min(MAX_TIME, max(0, int(self._wall())))
        elif kind in ("tool_start", "tool_end"):
            if s.turn != turn:
                return
            if kind == "tool_start" and ident not in s.tools and len(s.tools) < MAX_PENDING:
                s.tools[ident] = (ev["tool"], now)
                s.recent_work = None
            elif kind == "tool_end" and ident in s.tools:
                tool, started = s.tools.pop(ident)
                # Keep a short burst visible even if both edges landed before the USB snapshot.
                if not s.tools and not s.waits and now - started < SHORT_TOOL_LIMIT:
                    s.recent_work = (tool, now + WORK_HOLD)
            else:
                return
        elif kind == "wait_start":
            if ident in s.waits or len(s.waits) >= MAX_PENDING:
                return
            wait_kind = ev["kind"]
            s.waits[ident] = Wait(wait_kind, now, 0 if wait_kind == "approval" else None)
            s.recent_work = None
        elif kind == "wait_end":
            if s.waits.pop(ident, None) is None:
                return
        elif kind == "compact_start":
            if ident in s.compacts or len(s.compacts) >= MAX_PENDING:
                return
            s.compacts.add(ident)
        elif kind == "compact_end":
            if ident not in s.compacts:
                return
            s.compacts.remove(ident)
        else:
            s.disposed = True
            s.tools.clear()
            s.recent_work = None
            s.waits.clear()
            s.compacts.clear()
        self._order += 1
        s.order = self._order
        s.last = now
        if s.turn is not None:
            s.turn_since = now

    @staticmethod
    def _effective(s, now):
        if s.disposed:
            return 0, "idle", "空闲", ""
        if s.waits:
            wait = next(reversed(s.waits.values()))
            return 6, "waiting", WAIT_LABELS[wait.kind], ""
        if s.turn is not None and now - s.turn_since < ACTIVE_TTL:
            if s.tools:
                tool, _started = next(reversed(s.tools.values()))
                return 5, "working", TOOL_LABELS[tool], tool
            if s.recent_work is not None:
                tool, until = s.recent_work
                if now < until:
                    return 4, "working", TOOL_LABELS[tool], tool
            if s.compacts:
                return 3, "compacting", "思考中", ""
            return 3, "thinking", "思考中", ""
        if s.compacts and now - s.last < ACTIVE_TTL:
            return 3, "compacting", "思考中", ""
        if s.terminal == "error" and now - s.terminal_since < ERROR_HOLD:
            return 2, "error", "执行出错", ""
        if s.terminal == "done" and now - s.terminal_since < DONE_HOLD:
            return 1, "done", "已完成", ""
        return 0, "idle", "空闲", ""

    def take_approval_cue(self, *, live: bool) -> bool:
        """Consume due slots; return one live cue for any simultaneously due approvals."""
        with self._lock:
            now = self._clock()
            live = live and (not self._require_relay or now - self._host_at < RELAY_TTL)
            cue = False
            for session in self._sessions.values():
                for wait in session.waits.values():
                    if wait.next_cue is None:
                        continue
                    age = now - wait.since
                    slot = min(int(age // APPROVAL_CUE_INTERVAL), APPROVAL_CUE_COUNT - 1)
                    if slot < wait.next_cue:
                        continue
                    wait.next_cue = slot + 1 if slot + 1 < APPROVAL_CUE_COUNT else None
                    if live and age - slot * APPROVAL_CUE_INTERVAL < APPROVAL_CUE_WINDOW:
                        cue = True
            return cue

    def snapshot(self) -> Snapshot | None:
        with self._lock:
            now = self._clock()
            relay_ready = now - self._host_at < RELAY_TTL
            if self._require_relay and not relay_ready:
                return None
            self._expire(now)
            best = ((0, -1), "idle", "空闲", "")
            active = 0
            for s in self._sessions.values():
                rank, state, label, tool = self._effective(s, now)
                active += rank >= 3
                if (rank, s.order) > best[0]:
                    best = ((rank, s.order), state, label, tool)
            _, state, label, tool = best
            status = self._host_status if relay_ready else None
            local = time.localtime(self._wall())
            day = local.tm_year * 10000 + local.tm_mon * 100 + local.tm_mday
            same_day = status is not None and status['day'] == day
            tokens = status['tokens'] if same_day else None
            return Snapshot(state, label, tool, active, self._dn, self._bi, self._ld, tokens,
                            status['minor'] if status else None, status['currency'] if status else None,
                            tuple(status.get('token_history', ())) if same_day else (),
                            tuple(status.get('balance_history', ())) if status else ())
