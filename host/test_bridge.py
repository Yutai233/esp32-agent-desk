"""Exercise the privacy boundary, multi-session fold, HTTP, and USB scheduler."""

from contextlib import redirect_stdout
import http.client
from io import StringIO
import json
import threading
import time
import unittest

from host.board_capture import Capture
from host.bridge import RelayServer
from host.model import ACTIVE_TTL, DONE_HOLD, ERROR_HOLD, MAX_UINT32, WAIT_TTL, WORK_HOLD, Aggregator, parse_event
from host.replay import LIFECYCLE, replay
from host.replay_wire import wire_steps
from host.transport import BAUD, MAX_FRAME, Publisher, SerialLink, encode_frame

A, B, C, D = ('0' * 32, '1' * 32, '2' * 32, '3' * 32)


def body(event, seq=1, sid=A, **fields):
    return json.dumps(dict(v=1, event=event, session_id=sid, seq=seq, **fields)).encode()


class Clock:
    now = 100.0

    def __call__(self):
        return self.now

    def advance(self, seconds):
        self.now += seconds


class CaptureTests(unittest.TestCase):
    def test_metrics_and_view_survive_fragmented_serial_reads(self):
        class Port:
            chunks = iter((b'M,5000000,60000,57500,26', b'000,40,2\r\nV,5001000,3,1,2,4,0\n',
                           b'R,3,1,0,0\nM,invalid\n'))
            in_waiting = 1

            def read(self, _size):
                return next(self.chunks)

        capture = Capture(Port())
        with redirect_stdout(StringIO()):
            capture.read()
            self.assertEqual(capture.metrics, [])
            capture.read()
            capture.read()
        self.assertEqual(capture.metrics, [(5000000, 60000, 57500, 26000, 40, 2)])
        self.assertEqual(capture.views, [(5001000, 3, 1, 2, 4, 0)])
        self.assertEqual(capture.rx, [(3, 1, 0, 0)])


class FoldTests(unittest.TestCase):
    def setUp(self):
        self.clock = Clock()
        self.model = Aggregator(self.clock, lambda: 1_795_268_700, instance_id=41209)

    def post(self, *args, **kwargs):
        self.model.accept(body(*args, **kwargs))

    def assert_state(self, state, sessions, tool=''):
        actual = self.model.snapshot()
        self.assertEqual((actual.state, actual.sessions, actual.tool), (state, sessions, tool))

    def test_priority_and_parallel_work(self):
        self.assert_state('idle', 0)
        self.post('turn_start', turn_id=1)
        self.post('compact_start', 2, id=C)
        self.assert_state('compacting', 1)
        self.post('turn_start', 1, B, turn_id=1)
        self.assert_state('thinking', 2)
        self.post('tool_start', 2, B, turn_id=1, id=C, tool='read')
        self.post('tool_start', 3, B, turn_id=1, id=D, tool='command')
        self.assert_state('working', 2, 'command')
        self.post('tool_end', 4, B, turn_id=1, id=D)
        self.assert_state('working', 2, 'read')
        self.post('wait_start', 3, id=C, kind='approval')
        self.assert_state('waiting', 2)
        self.assertEqual(self.model.snapshot().label, '等待确认')
        self.post('wait_end', 4, id=C)
        self.post('turn_end', 5, B, turn_id=1, outcome='error')
        self.assert_state('compacting', 1)
        self.post('compact_end', 5, id=C)
        self.post('turn_end', 6, turn_id=1, outcome='completed')
        self.assert_state('error', 0)
        self.clock.advance(2)
        self.post('turn_start', 7, turn_id=2)
        self.post('turn_end', 8, turn_id=2, outcome='completed')
        self.clock.advance(ERROR_HOLD - 2)
        self.assert_state('done', 0)
        self.clock.advance(DONE_HOLD)
        self.assert_state('idle', 0)
        self.assertEqual((self.model.snapshot().dn, self.model.snapshot().ld), (2, 1_795_268_700))

    def test_long_tool_does_not_linger_and_duplicate_end_does_not_create_work(self):
        self.post('turn_start', turn_id=1)
        self.post('tool_start', 2, turn_id=1, id=C, tool='command')
        self.clock.advance(1)
        self.assert_state('working', 1, 'command')
        self.post('tool_end', 3, turn_id=1, id=C)
        self.assert_state('thinking', 1)
        self.post('tool_end', 4, turn_id=1, id=C)
        self.assert_state('thinking', 1)

    def test_recent_work_never_overrides_wait_or_another_live_tool(self):
        self.post('turn_start', turn_id=1)
        self.post('turn_start', 1, B, turn_id=1)
        self.post('tool_start', 2, turn_id=1, id=C, tool='write')
        self.post('tool_end', 3, turn_id=1, id=C)
        self.assert_state('working', 2, 'write')
        self.post('tool_start', 2, B, turn_id=1, id=D, tool='command')
        self.assert_state('working', 2, 'command')
        self.post('wait_start', 4, id=C, kind='approval')
        self.assert_state('waiting', 2)
        self.post('wait_end', 5, id=C)
        self.assert_state('working', 2, 'command')
        self.post('turn_end', 3, B, turn_id=1, outcome='completed')
        self.assert_state('thinking', 1)

    def test_tool_ending_during_wait_does_not_linger(self):
        self.post('turn_start', turn_id=1)
        self.post('tool_start', 2, turn_id=1, id=C, tool='read')
        self.post('wait_start', 3, id=D, kind='question')
        self.post('tool_end', 4, turn_id=1, id=C)
        self.assert_state('waiting', 1)
        self.post('wait_end', 5, id=D)
        self.assert_state('thinking', 1)

    def test_turn_end_discards_recent_work_and_keeps_terminal_state(self):
        for turn, outcome, expected in ((1, 'completed', 'done'), (2, 'error', 'error'), (3, 'cancelled', 'idle')):
            with self.subTest(outcome=outcome):
                seq = (turn - 1) * 4 + 1
                self.post('turn_start', seq, turn_id=turn)
                self.post('tool_start', seq + 1, turn_id=turn, id=C, tool='write')
                self.post('tool_end', seq + 2, turn_id=turn, id=C)
                self.assert_state('working', 1, 'write')
                self.post('turn_end', seq + 3, turn_id=turn, outcome=outcome)
                self.assert_state(expected, 0)
        self.assertEqual(self.model.snapshot().dn, 1)

    def test_no_inference_from_tools_cancellation_or_foreign_events(self):
        self.post('turn_start', turn_id=1)
        self.post('tool_start', 2, turn_id=1, id=C, tool='other')
        self.assert_state('working', 1, 'other')
        self.clock.advance(WORK_HOLD)
        self.post('tool_end', 3, turn_id=1, id=C)
        self.assert_state('thinking', 1)
        self.post('turn_end', 4, turn_id=0, outcome='completed')
        self.post('turn_start', 2, turn_id=2)
        self.assert_state('thinking', 1)
        self.post('turn_end', 5, turn_id=1, outcome='cancelled')
        self.post('turn_end', 6, turn_id=1, outcome='completed')
        self.post('turn_end', 1, B, turn_id=1, outcome='completed')
        self.assert_state('idle', 0)
        self.assertEqual(self.model.snapshot().dn, 0)

    def test_wait_outlasts_turn_then_expires_and_disposal_wins(self):
        self.post('turn_start', turn_id=1)
        self.post('wait_start', 2, id=C, kind='question')
        self.post('turn_end', 3, turn_id=1, outcome='completed')
        self.clock.advance(WAIT_TTL - 0.01)
        self.assert_state('waiting', 1)
        self.clock.advance(0.01)
        self.assert_state('idle', 0)
        self.post('wait_start', 4, id=D, kind='question')
        self.post('session_end', 5)
        self.post('turn_start', 6, turn_id=2)
        self.assert_state('idle', 0)

    def test_stale_activity_and_counter_rollover(self):
        self.post('turn_start', turn_id=1)
        self.clock.advance(ACTIVE_TTL)
        self.assert_state('idle', 0)
        self.model._dn = MAX_UINT32
        self.post('turn_end', 2, turn_id=1, outcome='completed')
        self.assertEqual(self.model.snapshot().dn, 1)
        self.assertNotEqual(self.model.snapshot().bi, 41209)

    def test_sensitive_and_unbounded_envelopes_rejected(self):
        payloads = [
            body('turn_start', turn_id=True), body('turn_start', seq=MAX_UINT32 + 1, turn_id=1),
            body('tool_start', turn_id=1, id=C, tool='read C:/secret.txt'),
            body('turn_start', turn_id=1, prompt='private'), body('turn_start', sid='raw-name', turn_id=1),
            body('turn_end', turn_id=1, outcome={'message': 'private'}), body('unknown'),
            body('turn_start', turn_id=1).replace(b'"v": 1', b'"v": 1, "v": 1'),
            b'{"v": NaN}', b'\xff', b'[]',
        ]
        for payload in payloads:
            with self.subTest(payload=payload), self.assertRaises(ValueError):
                parse_event(payload)


class HttpTests(unittest.TestCase):
    def test_only_sanitized_loopback_post_and_optional_auth(self):
        aggregate, wake = Aggregator(), threading.Event()
        token = '0123456789abcdef'
        with RelayServer(0, aggregate, wake, ('Bearer ' + token).encode()) as server:
            thread = threading.Thread(target=server.serve_forever, kwargs={'poll_interval': 0.01}, daemon=True)
            thread.start()
            port = server.server_port
            self.assertEqual(server.server_address[0], '127.0.0.1')

            def post(payload, overrides=None, path='/event', method='POST'):
                headers = {'Content-Type': 'application/json', 'Authorization': 'Bearer ' + token}
                headers.update(overrides or {})
                conn = http.client.HTTPConnection('127.0.0.1', port, timeout=2)
                try:
                    conn.request(method, path, payload, headers)
                    res = conn.getresponse()
                    return res.status, res.read()
                finally:
                    conn.close()

            try:
                good = body('turn_start', turn_id=1)
                cases = [
                    (good, {'Host': 'evil.example'}, '/event', 'POST', 403),
                    (good, {'Origin': 'http://evil.example'}, '/event', 'POST', 403),
                    (good, {'Authorization': 'Bearer wrong'}, '/event', 'POST', 403),
                    (good, {'Content-Type': 'text/plain'}, '/event', 'POST', 415),
                    (b'x' * 513, {}, '/event', 'POST', 413),
                    (body('turn_start', turn_id=1, text='private'), {}, '/event', 'POST', 400),
                    (good, {}, '/event?private', 'POST', 404),
                    (good, {}, '/event', 'GET', 501),
                ]
                for payload, headers, path, method, expected in cases:
                    self.assertEqual(post(payload, headers, path, method), (expected, b''))
                self.assertFalse(wake.is_set())
                self.assertEqual(post(good), (204, b''))
                self.assertTrue(wake.is_set())
                self.assertEqual(aggregate.snapshot().state, 'thinking')
            finally:
                server.shutdown()
                thread.join(2)


class StubSink:
    def __init__(self):
        self.frames = []
        self.available = True
        self.fail = False

    def ensure(self):
        return self.available

    def send(self, frame):
        self.frames.append(frame)
        return not self.fail


class RelayStatusTests(unittest.TestCase):
    def test_status_gates_ds_and_preserves_real_zero(self):
        clock = Clock()
        wall = Clock()
        wall.now = 1_795_268_700
        local = time.localtime(wall.now)
        day = local.tm_year * 10000 + local.tm_mon * 100 + local.tm_mday
        model = Aggregator(clock, wall, instance_id=42, require_relay=True)
        sink = StubSink()
        publisher = Publisher(sink)
        publisher.tick(clock(), model.snapshot())
        self.assertEqual([f['t'] for f in sink.frames], ['ping'])
        status = dict(v=1, event='host_status', relay=A, day=day, tokens=0, minor=0, currency=1,
                      token_history=[0, None, 36, 450, 2, 1, 0], balance_history=[25, 15, 0])
        model.accept(json.dumps(status).encode())
        publisher.tick(clock(), model.snapshot())
        frame = sink.frames[-1]
        self.assertEqual((frame['t'], frame['tok'], frame['bm'], frame['bc']), ('ds', 0, 0, 1))
        self.assertEqual((frame['th'], frame['bh']), (tuple(status['token_history']), (25, 15, 0)))
        model.accept(body('turn_start', turn_id=1))
        self.assertEqual(model.snapshot().state, 'thinking')
        wall.advance(86400)
        self.assertIsNone(model.snapshot().tokens)
        self.assertEqual(model.snapshot().token_history, ())
        self.assertEqual(model.snapshot().balance_history, (25, 15, 0))
        self.assertEqual(model.snapshot().minor, 0)
        clock.advance(12)
        publisher.tick(clock(), model.snapshot())
        self.assertEqual(sink.frames[-1]['t'], 'ping')
        model.accept(json.dumps(dict(v=1, event='host_status', relay=B, day=day, tokens=None, minor=None, currency=None)).encode())
        publisher.tick(clock(), model.snapshot())
        self.assertEqual(sink.frames[-1]['state'], 'idle')
        self.assertFalse({'tok', 'bm', 'bc'} & sink.frames[-1].keys())

    def test_host_status_strict_schema(self):
        good = dict(v=1, event='host_status', relay=A, day=20260228, tokens=2, minor=-12, currency=2,
                    token_history=[None, 0, 1, 2, 3, 4, 2], balance_history=[10, -2, -12])
        self.assertEqual(parse_event(json.dumps(good).encode()), good)
        for bad in (dict(day=20260229), dict(tokens=True), dict(tokens=2**53), dict(currency=3),
                    dict(minor=None), dict(minor=10**11), dict(wallet='private'), dict(relay='profile-id'),
                    dict(token_history=[2]), dict(token_history=[False] * 6 + [2]),
                    dict(token_history=[0] * 7), dict(balance_history=[-12]),
                    dict(balance_history=[-12] * 17), dict(balance_history=[0, 12])):
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                parse_event(json.dumps(dict(good, **bad)).encode())


class ApprovalCueTests(unittest.TestCase):
    def setUp(self):
        self.clock, self.sink = Clock(), StubSink()
        self.model = Aggregator(self.clock, instance_id=1)
        self.publisher = Publisher(self.sink)
        self.tick(0)

    def post(self, *args, **kwargs):
        self.model.accept(body(*args, **kwargs))

    def tick(self, offset):
        self.clock.now = 100 + offset
        self.publisher.tick(self.clock(), self.model.snapshot(), self.model.take_approval_cue)

    def cues(self):
        return [encode_frame(frame) for frame in self.sink.frames if frame['t'] == 'ds.approval']

    def test_only_approval_has_three_independent_absolute_slots(self):
        self.post('wait_start', id=C, kind='question')
        self.tick(0)
        self.assertEqual(self.cues(), [])
        self.post('wait_start', 2, id=D, kind='approval')
        self.tick(0)
        self.assertEqual(self.cues(), [b'{"t":"ds.approval"}\n'])
        self.assertEqual(len(self.cues()[0]), 20)
        # Repeated snapshots and duplicate wait edges must not reset this schedule.
        self.tick(0.1)
        self.post('wait_start', 3, id=D, kind='approval')
        self.tick(4.99)
        self.assertEqual(len(self.cues()), 1)
        self.tick(5)
        self.tick(9.99)
        self.assertEqual(len(self.cues()), 2)
        self.tick(10)
        self.tick(10.1)
        self.tick(15)
        self.assertEqual(len(self.cues()), 3)
        self.assertEqual(self.model.snapshot().state, 'waiting')

    def test_another_request_uses_own_slots_and_answer_stops_its_cues(self):
        self.post('wait_start', id=C, kind='approval')
        self.tick(0)
        self.tick(2)
        self.post('wait_start', 2, id=D, kind='approval')
        self.tick(2)
        self.post('wait_end', 3, id=C)
        self.tick(5)
        self.assertEqual(len(self.cues()), 2)
        self.tick(7)
        self.assertEqual(len(self.cues()), 3)
        self.post('session_end', 4)
        self.tick(12)
        self.assertEqual(len(self.cues()), 3)

    def test_fast_answer_and_overlapping_slots(self):
        self.post('wait_start', id=C, kind='approval')
        self.post('wait_end', 2, id=C)
        self.tick(0)
        self.assertEqual(self.cues(), [])
        self.post('wait_start', 3, id=D, kind='approval')
        self.post('wait_start', 1, B, id=C, kind='approval')
        for offset, expected in ((0, 1), (5, 2), (10, 3), (11, 3)):
            self.tick(offset)
            self.assertEqual(len(self.cues()), expected)

    def test_disconnected_reconnect_and_sleep_do_not_replay_missed_slots(self):
        self.sink.available = False
        self.post('wait_start', id=C, kind='approval')
        self.tick(0)
        self.sink.available = True
        self.tick(0.2)
        self.assertEqual(self.cues(), [])
        # No publisher tick from t=0.2 through t=5.5, as when a host sleeps.
        self.tick(5.5)
        self.assertEqual(self.cues(), [])
        self.tick(10.1)
        self.assertEqual(len(self.cues()), 1)

    def test_reconnect_does_not_emit_a_slot_due_on_its_handshake_tick(self):
        self.post('wait_start', id=C, kind='approval')
        self.tick(0)
        self.sink.available = False
        self.tick(4.9)
        self.sink.available = True
        self.tick(5.1)
        self.tick(5.2)
        self.assertEqual(len(self.cues()), 1)
        self.tick(10)
        self.assertEqual(len(self.cues()), 2)

    def test_ambiguous_write_is_not_retried(self):
        original_send = self.sink.send
        self.sink.send = lambda frame: original_send(frame) and frame['t'] != 'ds.approval'
        self.post('wait_start', id=C, kind='approval')
        self.tick(0)
        self.assertEqual(len(self.cues()), 1)  # Attempted delivery, no retry.
        self.sink.send = original_send
        self.tick(0.1)
        self.tick(0.2)
        self.assertEqual(len(self.cues()), 1)
        self.tick(5)
        self.assertEqual(len(self.cues()), 2)

    def test_answer_and_delay_during_state_write_skip_cue(self):
        self.post('wait_start', id=C, kind='approval')
        original_send = self.sink.send

        def answer_during_write(frame):
            if frame['t'] == 'ds':
                self.post('wait_end', 2, id=C)
            return original_send(frame)

        self.sink.send = answer_during_write
        self.tick(0)
        self.assertEqual(self.cues(), [])
        self.sink.send = original_send
        self.tick(1)
        self.post('wait_start', 3, id=D, kind='approval')

        def delayed_write(frame):
            if frame['t'] == 'ds':
                self.clock.advance(1)
            return original_send(frame)

        self.sink.send = delayed_write
        self.tick(1.1)
        self.assertEqual(self.cues(), [])
        self.sink.send = original_send
        self.tick(6.1)
        self.assertEqual(len(self.cues()), 1)

    def test_stale_relay_never_sends_approval(self):
        self.model = Aggregator(self.clock, instance_id=1, require_relay=True)
        self.post('wait_start', id=C, kind='approval')
        self.tick(0)
        self.assertEqual(self.cues(), [])
        status = dict(v=1, event='host_status', relay=A, day=20260228, tokens=None, minor=None, currency=None)
        self.model.accept(json.dumps(status).encode())
        self.tick(0.1)
        self.assertEqual(self.cues(), [])
        self.tick(5)
        self.assertEqual(len(self.cues()), 1)


class UsbTests(unittest.TestCase):
    def test_short_tool_between_publisher_ticks_is_sent_for_two_seconds(self):
        clock, sink = Clock(), StubSink()
        model = Aggregator(clock, instance_id=1)
        publisher = Publisher(sink)
        model.accept(body('turn_start', turn_id=1))
        publisher.tick(clock(), model.snapshot())
        model.accept(body('tool_start', 2, turn_id=1, id=C, tool='write'))
        clock.advance(0.01)
        model.accept(body('tool_end', 3, turn_id=1, id=C))
        expires = clock() + 2
        publisher.tick(clock(), model.snapshot())
        self.assertEqual((sink.frames[-1]['state'], sink.frames[-1]['tool']), ('working', 'write'))
        clock.now = expires - 0.01
        snapshot = model.snapshot()
        self.assertEqual(snapshot.state, 'working')
        publisher.tick(clock(), snapshot)
        clock.now = expires
        publisher.tick(clock(), model.snapshot())
        self.assertEqual([f['state'] for f in sink.frames if f['t'] == 'ds'], ['thinking', 'working', 'thinking'])

    def test_ping_state_timing_and_reconnect_snapshot(self):
        sink = StubSink()
        publisher = Publisher(sink)
        model = Aggregator(instance_id=1)
        for now in (0, 1, 2, 4, 5):
            publisher.tick(now, model.snapshot())
        self.assertEqual([f['t'] for f in sink.frames], ['ping', 'ds', 'ping', 'ping', 'ds'])
        model.accept(body('turn_start', turn_id=1))
        publisher.tick(5.1, model.snapshot())
        self.assertEqual(sink.frames[-1]['state'], 'thinking')
        sink.fail = True
        publisher.tick(6, model.snapshot())
        sink.available = False
        publisher.tick(7, model.snapshot())
        sink.available, sink.fail = True, False
        publisher.tick(8, model.snapshot())
        self.assertEqual([f['t'] for f in sink.frames[-2:]], ['ping', 'ds'])
        encoded = encode_frame(sink.frames[-1])
        self.assertIn('思考中'.encode(), encoded)
        self.assertEqual(encoded.count(b'\n'), 1)
        with self.assertRaises(ValueError):
            encode_frame({'oversize': '私' * 2048})

    def test_serial_only_selected_port_retries_and_closes_short_write(self):
        clock, handles = Clock(), []

        class FakeSerial:
            def __init__(self, **settings):
                self.settings = settings
                self.closed = False
                handles.append(self)

            def open(self):
                self.assert_config = (self.port, self.dtr, self.rts)
                if len(handles) == 1:
                    raise OSError('port unavailable')

            def write(self, data):
                return len(data) - 1 if len(handles) == 2 else len(data)

            def close(self):
                self.closed = True

        link = SerialLink('COM7', FakeSerial, clock)
        self.assertFalse(link.ensure())
        self.assertTrue(handles[0].closed)
        self.assertFalse(link.ensure())
        self.assertEqual(len(handles), 1)
        clock.advance(2)
        self.assertTrue(link.ensure())
        self.assertEqual(handles[-1].settings['baudrate'], BAUD)
        self.assertEqual(handles[-1].assert_config, ('COM7', False, False))
        self.assertFalse(link.send(b'frame\n'))
        self.assertTrue(handles[-1].closed)
        clock.advance(2)
        self.assertTrue(link.ensure())
        self.assertTrue(link.send(b'frame\n'))
        link.close()
        self.assertTrue(handles[-1].closed)

    def test_lifecycle_replay_is_fictional_and_conserves_done_counter(self):
        sink, clock = StubSink(), Clock()
        replay(sink, LIFECYCLE, 1, monotonic=clock, wall=lambda: 1234, sleep=clock.advance)
        snapshots = [frame for frame in sink.frames if frame['t'] == 'ds']
        self.assertEqual({frame['state'] for frame in snapshots}, {'idle', 'thinking', 'compacting', 'working', 'waiting', 'done', 'error'})
        self.assertEqual({frame['bi'] for frame in snapshots}, {snapshots[0]['bi']})
        self.assertEqual((snapshots[-1]['dn'], snapshots[-1]['ld']), (1, 1234))

    def test_wire_scenario_keeps_boundaries_and_restart_counters(self):
        writes = [data for _, data, _ in wire_steps(41, 1234)]
        self.assertEqual(len(writes), 9)
        self.assertTrue(writes[0].endswith(b'\r\n'))
        self.assertEqual(json.loads(writes[0])['t'], 'ping')
        self.assertNotIn(b'\n', writes[1])
        with self.assertRaises(UnicodeDecodeError):
            writes[1].decode('utf-8')
        line, duplicate = (writes[1] + writes[2]).splitlines()
        self.assertEqual(line, duplicate)
        self.assertEqual(json.loads(line)['label'], '思考中')
        invalid, unknown_type, unknown_state, oversized, recovered = writes[3].splitlines()
        with self.assertRaises(json.JSONDecodeError):
            json.loads(invalid)
        self.assertEqual(json.loads(unknown_type)['t'], 'unknown')
        self.assertEqual(json.loads(unknown_state)['state'], 'unknown')
        self.assertEqual(len(oversized), MAX_FRAME + 1)
        self.assertEqual(json.loads(recovered)['state'], 'working')
        frames = [json.loads(data) for data in writes[4:]]
        self.assertEqual([(f['bi'], f['dn'], f['ld']) for f in frames],
                         [(41, 1, 1234), (41, 1, 1234), (42, 8, 1234), (42, 3, 1234), (42, 9, 1234)])


if __name__ == '__main__':
    unittest.main()
