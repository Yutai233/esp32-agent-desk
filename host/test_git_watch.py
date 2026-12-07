import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import MagicMock, Mock, patch

from host import bridge, git_watch
from host.model import MAX_UINT32
from host.transport import Publisher, encode_frame

UNKNOWN = {'t': 'git.push', 'state': 'unknown'}
DISABLED = {'t': 'git.push', 'state': 'disabled'}
NO_UPSTREAM = {'t': 'git.push', 'state': 'no_upstream'}


@unittest.skipUnless(shutil.which('git'), 'Git is not installed')
class LocalGitTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(dir=Path(__file__).resolve().parent)
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name) / ('repo-' + '\u6d4b' * 30)
        self.root.mkdir()
        self.env = {key: value for key, value in os.environ.items() if not key.upper().startswith('GIT_')}
        self.env.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM='1',
                        GIT_AUTHOR_NAME='Test', GIT_AUTHOR_EMAIL='test@example.invalid',
                        GIT_COMMITTER_NAME='Test', GIT_COMMITTER_EMAIL='test@example.invalid')
        self.git('init', '-q', '-b', 'main')
        self.tree = self.git('mktree', data=b'')

    def git(self, *args, data=None):
        return subprocess.run(['git', *args], cwd=self.root, env=self.env, input=data, capture_output=True,
                              check=True, timeout=5).stdout.decode('utf-8').strip()

    def commit(self, name, parent=None):
        args = ('-p', parent) if parent else ()
        return self.git('commit-tree', self.tree, '-m', name, *args)

    def configure_upstream(self, commit):
        self.git('config', 'remote.origin.url', 'not-contacted')
        self.git('config', 'remote.origin.fetch', '+refs/heads/*:refs/remotes/origin/*')
        self.git('config', 'branch.main.remote', 'origin')
        self.git('config', 'branch.main.merge', 'refs/heads/main')
        self.git('update-ref', 'refs/remotes/origin/main', commit)

    def read(self):
        return git_watch._read_ahead(self.root)

    def test_equal_ahead_diverged_behind_and_current_branch(self):
        base = self.commit('base')
        local = self.commit('local', base)
        remote = self.commit('remote', base)
        self.git('update-ref', 'refs/heads/main', base)
        self.configure_upstream(base)
        expected = {'t': 'git.push', 'state': 'ok', 'repo': 'repo-' + '?' * 19, 'branch': 'main'}
        self.assertEqual(self.read(), dict(expected, ahead=0))
        self.git('update-ref', 'refs/heads/main', local)
        self.assertEqual(self.read(), dict(expected, ahead=1))
        self.git('update-ref', 'refs/remotes/origin/main', remote)
        self.assertEqual(self.read(), dict(expected, ahead=1))
        self.git('update-ref', 'refs/heads/main', base)
        self.assertEqual(self.read(), dict(expected, ahead=0))

        branch = 'topic/' + '\u5206' * 36
        self.git('update-ref', f'refs/heads/{branch}', local)
        self.git('config', f'branch.{branch}.remote', '.')
        self.git('config', f'branch.{branch}.merge', 'refs/heads/main')
        self.git('symbolic-ref', 'HEAD', f'refs/heads/{branch}')
        frame = self.read()
        self.assertEqual(frame, dict(expected, ahead=1, branch='topic/' + '?' * 26))
        encoded = encode_frame(frame)
        self.assertEqual(json.loads(encoded), frame)
        self.assertEqual(encoded.count(b'\n'), 1)
        self.assertNotIn(str(self.root.parent).encode(), encoded)

    def test_unborn_no_upstream_broken_upstream_detached_and_invalid_directory(self):
        self.assertEqual(self.read(), UNKNOWN)
        base = self.commit('base')
        self.git('update-ref', 'refs/heads/main', base)
        self.assertEqual(self.read(), NO_UPSTREAM)
        self.configure_upstream(base)
        self.git('update-ref', '-d', 'refs/remotes/origin/main')
        self.assertEqual(self.read(), UNKNOWN)
        self.git('config', '--unset', 'remote.origin.fetch')
        self.assertEqual(self.read(), UNKNOWN)
        self.git('update-ref', '--no-deref', 'HEAD', base)
        self.assertEqual(self.read(), UNKNOWN)
        subdir = self.root / 'not-a-worktree'
        subdir.mkdir()
        self.assertEqual(git_watch._read_ahead(subdir), UNKNOWN)
        self.assertEqual(git_watch._read_ahead(subdir / 'missing'), UNKNOWN)

    def test_inherited_git_environment_cannot_redirect_the_worktree(self):
        self.git('update-ref', 'refs/heads/main', self.commit('base'))
        with patch.dict(os.environ, {'GIT_DIR': str(self.root / 'missing'),
                                    'GIT_WORK_TREE': str(self.root.parent), 'GIT_NAMESPACE': 'foreign',
                                    'GIT_CONFIG_COUNT': '1', 'GIT_CONFIG_KEY_0': 'core.bare',
                                    'GIT_CONFIG_VALUE_0': 'true'}):
            self.assertEqual(self.read(), NO_UPSTREAM)


class GitWatchTests(unittest.TestCase):
    def test_clamp_and_offline_bounded_processes(self):
        root = Path(__file__).resolve().parent
        reply = [subprocess.CompletedProcess([], 0, out) for out in (
            (root.as_posix() + '\n').encode('utf-8'), b'refs/heads/main\n',
            b'refs/heads/main\0commit\0aaaa\0refs/remotes/origin/main\n', b'42949672960\n',
        )]
        with patch.object(git_watch.subprocess, 'run', side_effect=reply) as run:
            self.assertEqual(git_watch._read_ahead(root),
                             {'t': 'git.push', 'state': 'ok', 'ahead': MAX_UINT32, 'repo': root.name, 'branch': 'main'})
        for call in run.call_args_list:
            self.assertEqual(call.args[0][:4], ['git', '--no-lazy-fetch', '-c', 'protocol.allow=never'])
            self.assertEqual(call.kwargs['cwd'], root)
            self.assertEqual(call.kwargs['timeout'], git_watch.GIT_TIMEOUT)
            self.assertEqual(call.kwargs['env']['GIT_ALLOW_PROTOCOL'], '')
        with patch.object(git_watch.subprocess, 'run', side_effect=subprocess.TimeoutExpired('git', 1)):
            self.assertEqual(git_watch._read_ahead(root), UNKNOWN)
        self.assertEqual(git_watch._label('   ', 24, 'repo'), 'repo')

    def test_worker_replaces_failed_samples_and_expires_cache(self):
        source = git_watch.GitAheadSource('.')
        ok = {'t': 'git.push', 'state': 'ok', 'ahead': 1, 'repo': 'repo', 'branch': 'main'}
        stop = Mock()
        stop.is_set.side_effect = [False, True, False, True]
        with patch.object(git_watch.time, 'monotonic', return_value=100) as clock:
            self.assertEqual(source.sample(), UNKNOWN)
            with patch.object(git_watch, '_read_ahead', side_effect=[ok, UNKNOWN]):
                source.poll(stop)
                stop.wait.assert_called_once_with(4.5)
                self.assertEqual(source.sample(), ok)
                clock.return_value = 100 + git_watch.MAX_AGE
                self.assertEqual(source.sample(), UNKNOWN)
                clock.return_value = 101
                source.poll(stop)
                self.assertEqual(source.sample(), UNKNOWN)

    def test_publisher_uses_independent_heartbeat_and_resends_after_reconnect(self):
        sink = Mock()
        sample = Mock(return_value=DISABLED)
        publisher = Publisher(sink, git_sample=sample)
        for now in (0, 1, 2):
            publisher.tick(now, None)
        self.assertEqual([call.args[0]['t'] for call in sink.send.call_args_list],
                         ['ping', 'git.push', 'ping', 'git.push'])
        sink.ensure.return_value = False
        publisher.tick(2.1, None)
        sink.ensure.return_value = True
        publisher.tick(2.2, None)
        self.assertEqual(sink.send.call_args.args[0], DISABLED)
        self.assertEqual(sample.call_count, 3)

    def test_main_wires_cli_and_disabled_without_opening_transports(self):
        for extra, expected in (([], DISABLED), (['--git-watch-dir', '.'], UNKNOWN),
                                (['--git-watch-dir', ''], DISABLED)):
            with self.subTest(extra=extra), patch.multiple(
                bridge, RelayServer=MagicMock(), make_sink=Mock(), WindowsSampler=Mock(),
                HeadsetSource=Mock(return_value=None), find_nvidia_smi=Mock(return_value=None),
            ), patch.object(bridge.threading, 'Thread') as thread, patch.dict(
                os.environ, {bridge.TOKEN_ENV: 'test-token-123456', bridge.LHM_SENSOR_ENV: ''},
            ):
                sink = bridge.make_sink.return_value
                bridge.WindowsSampler.return_value.sample.return_value = {}
                sink.ensure.side_effect = [True, KeyboardInterrupt]
                self.assertEqual(bridge.main(['--no-serial', *extra]), 0)
                self.assertEqual([call.args[0] for call in sink.send.call_args_list
                                  if call.args[0]['t'] == 'git.push'], [expected])
                workers = [call for call in thread.call_args_list if call.kwargs['name'] == 'git-watch']
                self.assertEqual(len(workers), int(expected == UNKNOWN))
                if workers:
                    self.assertTrue(workers[0].kwargs['daemon'])


if __name__ == '__main__':
    unittest.main()
