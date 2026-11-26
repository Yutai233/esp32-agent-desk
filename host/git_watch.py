"""Read the active branch's ahead count using only local Git data."""

from __future__ import annotations

import os
from pathlib import Path
import subprocess
import time

from .model import MAX_UINT32

POLL_INTERVAL = 4.5
GIT_TIMEOUT = 1.0
MAX_AGE = 10.0


def _label(value, width, fallback):
    return ''.join(char if ' ' <= char <= '~' else '?' for char in value[:width]).strip() or fallback


def _frame(state, **fields):
    return {'t': 'git.push', 'state': state, **fields}


def _read_ahead(directory):
    try:
        if os.name == 'nt' and str(directory).startswith('\\\\'):
            return _frame('unknown')
        root = directory.resolve(strict=True)
        if os.name == 'nt' and str(root).startswith('\\\\'):
            return _frame('unknown')
        env = {key: value for key, value in os.environ.items() if not key.upper().startswith('GIT_')}
        env.update(GIT_ALLOW_PROTOCOL='', GIT_TERMINAL_PROMPT='0', GIT_OPTIONAL_LOCKS='0',
                   GIT_CEILING_DIRECTORIES=str(root.parent))

        def git(*args, check=True):
            return subprocess.run(
                ['git', '--no-lazy-fetch', '-c', 'protocol.allow=never', *args], cwd=root, env=env,
                stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                timeout=GIT_TIMEOUT, check=check, creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0),
            )

        top = git('rev-parse', '--show-toplevel').stdout.removesuffix(b'\n')
        if not top or Path(top.decode('utf-8', 'surrogateescape')) != root:
            return _frame('unknown')
        head = git('symbolic-ref', '--quiet', 'HEAD').stdout.rstrip(b'\r\n').decode('utf-8', 'surrogateescape')
        if not head.startswith('refs/heads/') or head == 'refs/heads/':
            return _frame('unknown')
        branch = head[len('refs/heads/'):]
        record = git('for-each-ref', '--count=1', '--format=%(refname)%00%(objecttype)%00%(objectname)%00%(upstream)',
                     '--', head).stdout.rstrip(b'\r\n').decode('utf-8', 'surrogateescape')
        ref, kind, commit, upstream = record.split('\0')
        if ref != head or kind != 'commit':
            return _frame('unknown')
        if not upstream:
            merge = git('config', '--get', f'branch.{branch}.merge', check=False)
            return _frame('no_upstream' if merge.returncode == 1 else 'unknown')

        count = git('rev-list', '--count', f'{upstream}..{commit}', '--').stdout.strip()
        if not count.isdigit():
            return _frame('unknown')
        count = count.lstrip(b'0') or b'0'
        ahead = MAX_UINT32 if len(count) > 10 else min(int(count), MAX_UINT32)
        return _frame('ok', ahead=ahead, repo=_label(root.name, 24, 'repo'), branch=_label(branch, 32, 'branch'))
    except (OSError, ValueError, subprocess.SubprocessError):
        return _frame('unknown')


class GitAheadSource:
    def __init__(self, worktree):
        self._directory = Path(worktree).absolute() if worktree else None
        self._latest = (float('-inf'), _frame('unknown'))

    def poll(self, stop):
        if self._directory is None:
            return
        while not stop.is_set():
            start = time.monotonic()
            frame = _read_ahead(self._directory)
            end = time.monotonic()
            self._latest = (end, frame)
            stop.wait(max(0.0, POLL_INTERVAL - (end - start)))

    def sample(self):
        if self._directory is None:
            return _frame('disabled')
        updated, frame = self._latest
        return frame if time.monotonic() - updated < MAX_AGE else _frame('unknown')
