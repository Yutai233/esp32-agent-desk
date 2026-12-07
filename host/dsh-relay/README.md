# Agent-Desk (DSH plugin)

This Host bundle does two things:

1. **Relay**: observes native DSH turn, tool, waiting and compaction events and sends a small allowlisted envelope to the local bridge on `127.0.0.1:8765`. If the bridge is unavailable, DSH continues normally.
2. **Supervisor**: spawns and stops the Python bridge (`python -m host.bridge`) for you, with an **Agent-Desk** page in DSH Settings.

## Settings page

After a DSH restart (the client half is only picked up when the loader entry is reconstructed), open **Settings → Agent-Desk**:

- **启用桥接** — start the bridge on save and on the next DSH launch; turn it off to stop the child.
- **连接方式** — choose **仅本机接收**, **USB 串口** or **蓝牙 (BLE)**. USB and BLE are mutually exclusive. For USB use **检测串口** and select the port.
- **诊断日志** — adds `--diagnostics`, so the bridge echoes frames to the log panel.
- **Python 命令** — interpreter or full path used to spawn `host.bridge`.
- **待推送卡 · Git 仓库** — optional absolute path to a local Git worktree root; leave blank to disable. If the bridge is enabled, saving a changed path restarts it. The card only compares against the locally known upstream, without fetching or pushing. The device needs firmware with support for the third home slot's Git card.
- **空气质量 · 城市** — off by default. Search by city name (Chinese or Latin spelling), select an explicit result by region/country, and click **保存并应用**. Select **移除城市** and save to turn it off. On the device, add **空气质量** via **设置 → 卡片**. The board shows modeled U.S. AQI and PM2.5 (µg/m³), not station readings. Update the firmware, bundle and Python bridge together; on Windows, reinstall the Python requirements to add `tzdata`. See [AQI calculation and availability](<../README.md#34-主页空气质量预报>).
- **保存并应用** / **重启桥接** — save the draft and apply it to the bridge when enabled, or restart the running child.

The page shows the bridge process and BLE link separately. **已连接** means the board acknowledged an authenticated GATT write, not merely that the bridge process started.

### First use on Windows 10 22H2 or Windows 11

1. Power the board running BLE-enabled firmware. On the board, open **设置 → 连接 → 配对新电脑**. Within 60 seconds, choose the board in **Windows Settings → Bluetooth & devices → Add device → Bluetooth** and enter the six-digit code shown on the board. The plugin never asks for or stores it. See the [board pairing guide](<../README.md#72-找地址配对并回放>) for switching computers or clearing pairings.
2. In the ESP32 Agent Desk project directory, install the optional dependency with the same Python interpreter selected in the panel: `python -m pip install -r host/requirements-ble.txt`. If you use a virtual environment, specify its Python executable instead of `python` in both places.
3. Choose **蓝牙 (BLE)**, click **扫描设备**, and select `ESP32 Agent Desk XXXX` or enter its address manually. The scan uses the Python currently entered in the panel without saving it, only lists nearby ESP32 Agent Desk advertisers, and does not pair or connect. A board already connected may not advertise. Close any manually started bridge or bridge on another computer before handing the board over to this one.
4. Turn on **启用桥接** and click **保存并应用**. Next launch reuses the saved selection on this Windows host. To switch back, choose **USB 串口**, select your COM port, and save.

## Configuration file

Settings live outside the Cordis profile patch in a plain JSON file so the bridge can be toggled without restarting the plugin:

```
%DSH_HOME%\agent-buddy-bridge.json      (default: %USERPROFILE%\.dsh\agent-buddy-bridge.json)
```

```json
{
  "enabled": true,
  "transport": "usb",
  "comPort": "COM7",
  "bleAddress": "",
  "python": "python",
  "projectDir": "E:\\ESP\\esp32_project\\ESP32_Agent_Desk",
  "diagnostics": false,
  "gitWatchDir": "",
  "airCity": null
}
```

`AGENT_BUDDY_BRIDGE_CONFIG` overrides the path, `AGENT_BUDDY_PROJECT_DIR` overrides the default project directory. The file is written atomically; a damaged file falls back to defaults. When moving the project directory, update the saved `projectDir` (or the override if you use it) before restarting the bridge. If the plugin was installed from the old path, reinstall it from the new `host/dsh-relay` directory. Legacy configurations without `transport` continue to use USB when `comPort` is set, or local receive-only otherwise.

## Spawned command

```text
python -m host.bridge --listen-port 8765 --stop-on-stdin-eof [--port COM7 | --ble AA:BB:CC:DD:EE:FF --report-ble-status | --no-serial] [--diagnostics] [--git-watch-dir <worktree>] [--air-lat <latitude> --air-lon <longitude>]
```

The child receives a stdin pipe. Disabling the bridge or exiting DSH closes the pipe, so the child can release BLE before exiting. The supervisor refuses to replace anything already listening on `127.0.0.1:8765` (for example a manually started bridge) and says so on the settings page.

## Privacy

The relay never sends prompts, messages, answers, tool arguments or results, paths, raw identifiers, model names, credentials or wallet identifiers. It uses random session aliases and in-process keyed call correlation. With `metrics` enabled, the only additional values transmitted are the profile’s local-day token total, and one DeepSeek balance in minor units plus its currency. These are sent only to the loopback bridge; nothing is logged or replayed.

AQI is separate from the event relay. An explicit search sends the typed city name to [Open-Meteo Geocoding](https://open-meteo.com/en/docs/geocoding-api). Saving applies the selected city; if the bridge is enabled, it sends the selected coordinates to the [Air Quality API](https://open-meteo.com/en/docs/air-quality-api). This feature does not infer location or fetch a forecast when no city is selected. The local JSON stores only the selected city record, not search history, and the board receives readings, availability, and expiry—no city name or coordinates.

This bundle is version-pinned to the DSH event APIs it was authored against (`0.2.2-rc.5`).
