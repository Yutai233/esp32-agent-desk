# Agent Buddy bridge (DSH bundle)

This Host bundle does two things:

1. **Relay**: observes native DSH turn, tool, waiting and compaction events and sends a small allowlisted envelope to an Agent Buddy bridge on `127.0.0.1:8765`. If the bridge is unavailable, DSH continues normally.
2. **Supervisor**: spawns and stops the Python bridge (`python -m host.bridge`) for you, with an **Agent Buddy** page in DSH Settings.

## Settings page

After a DSH restart (the client half is only picked up when the loader entry is reconstructed), open **Settings → Agent Buddy**:

- **启用桥接** — start the bridge on save and on the next DSH launch; turn it off to stop the child.
- **串口** — the COM port to forward to (`--no-serial` when empty). Use **检测串口** to list the ports the configured Python can see.
- **诊断日志** — adds `--diagnostics`, so the bridge echoes every serial frame to the log panel.
- **Python 命令** — interpreter or full path used to spawn `host.bridge`.
- **待推送卡 · Git 仓库** — optional absolute path to a local Git worktree root; leave blank to disable. If the bridge is enabled, saving a changed path restarts it. The card only compares against the locally known upstream, without fetching or pushing. The device needs firmware with support for the third home slot's Git card.
- **保存并应用** / **重启桥接** — apply the draft, or restart the running child.

The page also shows the phase (off/starting/running/stopping/error), PID, listen address, uptime and the last 80 log lines of the child process.

## Configuration file

Settings live outside the Cordis profile patch in a plain JSON file so the bridge can be toggled without restarting the plugin:

```
%DSH_HOME%\agent-buddy-bridge.json      (default: %USERPROFILE%\.dsh\agent-buddy-bridge.json)
```

```json
{
  "enabled": true,
  "comPort": "COM7",
  "python": "python",
  "projectDir": "C:\\Projects\\esp32-agent-desk",
  "diagnostics": false,
  "gitWatchDir": ""
}
```

`AGENT_BUDDY_BRIDGE_CONFIG` overrides the path, `AGENT_BUDDY_PROJECT_DIR` overrides the project directory used as the child working directory. The file is written atomically; a damaged file falls back to defaults.

## Spawned command

```
python -m host.bridge --listen-port 8765 --stop-on-stdin-eof [--port COM7 | --no-serial] [--diagnostics] [--git-watch-dir <worktree>]
```

The child gets a stdin pipe that DSH never writes to: when DSH exits the pipe closes, and `--stop-on-stdin-eof` makes the bridge shut down instead of lingering. The supervisor refuses to start when something already listens on `127.0.0.1:8765` (for example a manually started bridge) and says so on the settings page.

## Privacy

The relay never sends prompts, messages, answers, tool arguments or results, paths, raw identifiers, model names, credentials or wallet identifiers. It uses random session aliases and in-process keyed call correlation. With `metrics` enabled, the only additional values transmitted are the profile’s local-day token total, and one DeepSeek balance in minor units plus its currency. These are sent only to the loopback bridge; nothing is logged or replayed.

This bundle is version-pinned to the DSH event APIs it was authored against (`0.2.2-rc.5`).
