// Agent-Desk bridge — Settings section for the browser half.
//
// This file is bundled by client/build.mjs into the lazy CommonJS factory that
// DSH's client module loader expects. It must not import Harness client packages
// directly (only `react` is taken from the module table); every control below is
// plain DOM styled with DSH theme tokens.
const React = require('react');
const h = React.createElement;
const { useState, useEffect, useId, useReducer, useRef, useSyncExternalStore } = React;

const CSS_ID = '@local/agent-buddy-dsh-relay';

/* ---------------------------------------------------------------- store */

function makeStore(connection) {
  const listeners = new Set();
  let snap = { phase: 'loading', data: null, error: null, busy: false };
  let timer = null;
  let alive = true;
  let inflight = false;
  let revision = 0;

  const publish = (patch) => { snap = { ...snap, ...patch }; for (const fn of listeners) fn(); };

  async function call(method, payload) {
    const result = await connection.rpc.call('/api', 'agent-buddy/' + method, payload || {});
    if (!result || !result.ok) throw new Error((result && result.error && (result.error.message || result.error.code)) || 'RPC 调用失败');
    return result.value;
  }

  async function refresh() {
    if (inflight || !alive || snap.busy) return;
    const requestRevision = revision;
    inflight = true;
    try {
      const data = await call('state');
      if (alive && requestRevision === revision) publish({ data, error: null, phase: 'ready' });
    } catch (e) {
      if (alive && requestRevision === revision) publish({ phase: snap.data ? 'ready' : 'error', error: String(e.message || e) });
    } finally {
      inflight = false;
    }
  }

  function schedule() {
    clearTimeout(timer);
    if (!alive) return;
    timer = setTimeout(() => { refresh().finally(schedule); }, 4000);
  }

  return {
    subscribe(fn) { listeners.add(fn); return () => listeners.delete(fn); },
    get() { return snap; },
    start() { alive = true; refresh().finally(schedule); },
    stop() { alive = false; clearTimeout(timer); },
    refresh,
    async save(patch) {
      revision += 1;
      publish({ busy: true });
      try {
        const data = await call('save', patch);
        publish({ data, error: null, busy: false });
        return data;
      } catch (e) { publish({ busy: false }); throw e; }
    },
    async restart() {
      revision += 1;
      publish({ busy: true });
      try {
        const data = await call('restart');
        publish({ data, busy: false });
        return data;
      } catch (e) { publish({ busy: false }); throw e; }
    },
    async ports() { return await call('ports'); },
    async bleDevices(python) { return await call('ble-devices', { python }); },
    async airCities(query, language) { return await call('air-cities', { query, language }); },
  };
}

/* ------------------------------------------------------------- controls */

function Field({ label, hint, hintId, control, extra }) {
  return h('div', { className: 'abb-field' },
    h('div', { className: 'abb-field__text' },
      h('div', { className: 'abb-field__label' }, label),
      hint ? h('div', { className: 'abb-hint', id: hintId }, hint) : null),
    h('div', { className: 'abb-field__control' }, control),
    extra ? h('div', { className: 'abb-field__extra' }, extra) : null);
}

function Switch({ checked, disabled, onChange, label }) {
  return h('button', {
    type: 'button', role: 'switch', 'aria-checked': checked ? 'true' : 'false', 'aria-label': label,
    className: 'abb-switch' + (checked ? ' abb-switch--on' : ''),
    disabled: !!disabled,
    onClick: () => { if (!disabled) onChange(!checked); },
  }, h('span', { className: 'abb-switch__thumb' }));
}

function phaseInfo(status, enabled) {
  if (!status) return { tone: 'idle', text: '读取中…' };
  if (status.phase === 'running') return { tone: 'ok', text: '运行中' };
  if (status.phase === 'starting') return { tone: 'busy', text: '启动中…' };
  if (status.phase === 'stopping') return { tone: 'busy', text: '停止中…' };
  if (status.phase === 'error') return { tone: 'error', text: '异常退出' };
  if (enabled && status.external) return { tone: 'warn', text: '端口被其他进程占用' };
  return { tone: 'idle', text: enabled ? '未运行' : '已停用' };
}

function SectionIcon({ size }) {
  const s = size || 16;
  return h('svg', { width: s, height: s, viewBox: '0 0 16 16', fill: 'none', 'aria-hidden': 'true' },
    h('rect', { x: 1.6, y: 3.2, width: 12.8, height: 8.4, rx: 1.6, stroke: 'currentColor', strokeWidth: 1.2 }),
    h('path', { d: 'M5.2 14h5.6', stroke: 'currentColor', strokeWidth: 1.2, strokeLinecap: 'round' }),
    h('circle', { cx: 8, cy: 7.4, r: 1.5, fill: 'currentColor' }));
}

/* -------------------------------------------------------------- section */

function AirCityField({ store, t, active, city, changed, pending, onChoose }) {
  const language = /^zh(?:-|$)/i.test(active) ? 'zh' : 'en';
  const hintId = useId();
  const [search, dispatch] = useReducer(airSearchReducer, initialAirSearch);
  const sequence = useRef(0);
  const searchInput = useRef(null);
  useEffect(() => () => { sequence.current += 1; }, []);
  const status = search.language === language ? search.status : 'idle';
  const searchDisabled = pending || status === 'loading' || search.query.trim().length < 2;

  async function submitSearch() {
    if (searchDisabled) return;
    const query = search.query.trim();
    const revision = ++sequence.current;
    dispatch({ type: 'search', revision, query: search.query, language });
    let result;
    try { result = await store.airCities(query, language); }
    catch { result = { status: 'error' }; }
    if (revision === sequence.current) dispatch({ type: 'done', revision, result });
  }

  function choose(nextCity) {
    if (pending) return;
    dispatch({ type: 'clear', revision: ++sequence.current });
    onChoose(nextCity);
    searchInput.current?.focus();
  }

  const isError = ['invalid', 'error', 'timeout'].includes(status);
  return h(Field, {
    label: t('label'), hint: t('hint'), hintId,
    control: h('div', { className: 'abb-inline abb-air-search' },
      h('input', { ref: searchInput, className: 'abb-input', value: search.query, maxLength: 80,
        placeholder: t('placeholder'), autoComplete: 'off', spellCheck: false, disabled: pending,
        'aria-label': t('query'), 'aria-describedby': hintId,
        onChange: e => dispatch({ type: 'edit', query: e.target.value, revision: ++sequence.current }),
        onKeyDown: e => {
          if (e.key === 'Enter' && !e.nativeEvent.isComposing && e.keyCode !== 229) {
            e.preventDefault();
            void submitSearch();
          }
        } }),
      h('button', { type: 'button', className: 'abb-btn', disabled: searchDisabled,
        onClick: submitSearch }, t('search'))),
    extra: h('div', { className: 'abb-air-details' },
      h('div', { className: 'abb-air-selected' },
        h('span', { role: 'status' }, city ? t('selected', { city: airCityLabel(city, t('separator')) }) : t('off')),
        city ? h('button', { type: 'button', className: 'abb-btn', disabled: pending,
          onClick: () => choose(null) }, t('remove')) : null),
      changed ? h('div', { className: 'abb-hint' }, t('unsaved')) : null,
      h('div', { role: 'status', className: 'abb-hint' + (isError ? ' abb-hint--error' : '') },
        status === 'idle' ? null : t(status === 'ok' ? 'choose' : status)),
      status === 'ok' ? h('ul', { className: 'abb-air-results', 'aria-label': t('choose') },
        airCityChoices(search.cities, t('separator')).map(({ city: result, label, detail }) =>
          h('li', { key: result.id }, h('button', { type: 'button', className: 'abb-btn abb-air-result', disabled: pending,
            onClick: () => choose(result) }, h('span', null, label),
            detail ? h('span', { className: 'abb-hint' }, detail) : null)))) : null),
  });
}

function BridgeSection({ store, airLocale }) {
  const snap = useSyncExternalStore(store.subscribe, store.get);
  const { active } = useSyncExternalStore(airLocale.subscribe, airLocale.snapshot);
  const t = airLocale.t;
  const data = snap.data;
  const config = data && data.config;
  const status = data && data.status;

  const [draft, setDraft] = useState(null);
  const [dirty, setDirty] = useState(false);
  const [airChanged, setAirChanged] = useState(false);
  const [busy, setBusy] = useState(false);
  const [message, setMessage] = useState(null);
  const [ports, setPorts] = useState(null);
  const [portsError, setPortsError] = useState(null);
  const [bleScan, setBleScan] = useState(null);
  const [scanning, setScanning] = useState(false);
  const [logOpen, setLogOpen] = useState(false);
  const logRef = useRef(null);

  useEffect(() => { store.start(); return () => store.stop(); }, []);

  // Polling must never overwrite what the user is editing.
  useEffect(() => {
    if (config && !dirty) setDraft({ ...config });
  }, [config, dirty]);

  const logText = status && Array.isArray(status.log) ? status.log.join('\n') : '';
  useEffect(() => {
    const node = logRef.current;
    if (node && logOpen) node.scrollTop = node.scrollHeight;
  }, [logText, logOpen]);

  const enabled = draft ? !!draft.enabled : !!(config && config.enabled);
  const output = (draft || config || {}).transport || (config && config.comPort ? 'usb' : 'none');
  const pill = snap.busy ? { tone: 'busy', text: '正在应用…' }
    : snap.error && data ? { tone: 'warn', text: '状态已过期' } : phaseInfo(status, !!(config && config.enabled));
  const pending = busy || scanning || !!snap.busy;

  function update(key, value) {
    setDraft((prev) => ({ ...(prev || config || {}), [key]: value }));
    setDirty(true);
    setMessage(null);
  }

  async function submit() {
    if (!draft || pending) return;
    setBusy(true);
    setMessage(null);
    try {
      const saved = await store.save({
        enabled: !!draft.enabled,
        transport: output,
        comPort: draft.comPort || '',
        bleAddress: draft.bleAddress || '',
        python: draft.python,
        diagnostics: !!draft.diagnostics,
        gitWatchDir: draft.gitWatchDir || '',
        ...(airChanged ? { airCity: draft.airCity ?? null } : {}),
      });
      setAirChanged(false);
      setDirty(false);
      const bridgeReady = saved.status?.phase === 'running' && saved.status.listening && !saved.status.external;
      setMessage({ kind: 'ok', text: t(draft.enabled && bridgeReady ? 'saveSuccess' : 'saved') });
    } catch (e) {
      setMessage({ kind: 'error', text: String(e.message || e) });
    } finally {
      setBusy(false);
    }
  }

  async function restartBridge() {
    if (pending) return;
    setBusy(true);
    setMessage(null);
    try {
      await store.restart();
      setMessage({ kind: 'ok', text: '已重启桥接' });
    } catch (e) {
      setMessage({ kind: 'error', text: String(e.message || e) });
    } finally {
      setBusy(false);
    }
  }

  async function detect() {
    if (pending) return;
    setBusy(true);
    setPortsError(null);
    try {
      const value = await store.ports();
      setPorts(Array.isArray(value && value.ports) ? value.ports : []);
      setPortsError((value && value.error) || null);
    } catch (e) {
      setPortsError(String(e.message || e));
    } finally {
      setBusy(false);
    }
  }

  async function detectBluetooth() {
    if (pending) return;
    setScanning(true);
    setBleScan(null);
    try {
      const found = await store.bleDevices(draft?.python ?? config.python);
      setBleScan({ devices: Array.isArray(found?.devices) ? found.devices : [], error: found?.error || null });
    } catch (e) {
      setBleScan({ devices: [], error: String(e.message || e) });
    } finally {
      setScanning(false);
    }
  }

  const header = h('header', { className: 'abb-head' },
    h('div', { className: 'abb-heading' },
      h('h2', { className: 'abb-title' }, 'Agent-Desk 桥接'),
      h('p', { className: 'abb-desc' }, '由插件启动本机的 Python 桥接进程：DSH 活动经它写入 ESP32 屏幕，进程随 DSH 一起结束。')),
    h('span', { className: 'abb-pill abb-pill--' + pill.tone }, h('i', { className: 'abb-dot' }), pill.text));

  if (!data) {
    return h('section', { className: 'abb' },
      header,
      h('p', { className: 'abb-desc' }, '正在读取桥接状态…'),
      snap.error ? h('div', { className: 'abb-alert abb-alert--error' },
        h('span', null, '无法读取状态：' + snap.error),
        h('button', { type: 'button', className: 'abb-btn', onClick: () => store.refresh() }, '重试')) : null);
  }

  const cell = (label, value) => h('div', { className: 'abb-cell' },
    h('span', { className: 'abb-cell__label' }, label),
    h('b', { className: 'abb-cell__value' }, value));

  const savedOutput = config.transport || (config.comPort ? 'usb' : 'none');
  const linkText = { waiting: '等待设备…', connected: '已连接', retrying: '未连接，正在重试…' };
  const outputValue = savedOutput === 'ble' ? '蓝牙 (BLE)' : savedOutput === 'usb' ? (config.comPort || 'USB 串口') : '仅本机接收';
  const bleSupported = status?.bleSupported === true;
  const linkStatus = snap.busy ? '正在应用…' : snap.error ? '状态已过期'
    : (linkText[status?.bleLink] || '未连接');
  const retryHint = !snap.busy && !snap.error && savedOutput === 'ble' && status?.bleLink === 'retrying';
  const externalHint = status?.external && config.enabled && status.phase === 'off'
    ? '先关闭命令行里手动启动的桥接，再点「重启桥接」。' : null;
  return h('section', { className: 'abb' },
    header,

    h('div', { className: 'abb-grid' },
      cell('桥接进程', status && status.pid ? 'PID ' + status.pid : pill.text),
      cell('监听地址', status ? '127.0.0.1:' + status.port : '—'),
      cell('已保存的连接方式', outputValue),
      cell(savedOutput === 'ble' ? '蓝牙链路' : '运行时长', savedOutput === 'ble'
        ? linkStatus : (status?.startedAt ? elapsed(status.startedAt) : '—'))),
    retryHint ? h('div', { className: 'abb-alert abb-alert--warn' },
      '确认开发板已上电、Windows 已配对、地址正确，且没有其他电脑或桥接正在连接。') : null,

    h('div', { className: 'abb-form' },
      h(Field, {
        label: '启用桥接',
        hint: '关闭并保存会立即停止进程。',
        control: h(Switch, { checked: enabled, disabled: pending, onChange: (v) => update('enabled', v), label: '启用桥接' }),
      }),
      h(Field, {
        label: '连接方式',
        hint: 'USB 和蓝牙一次只使用一种；仅本机接收时不会向屏幕发送数据。',
        control: h('select', { className: 'abb-input', value: output, disabled: pending,
          'aria-label': '连接方式', onChange: (e) => update('transport', e.target.value) },
          h('option', { value: 'none' }, '仅本机接收'),
          h('option', { value: 'usb' }, 'USB 串口'),
          h('option', { value: 'ble', disabled: !bleSupported && output !== 'ble' },
            bleSupported ? '蓝牙 (BLE)' : '蓝牙 (需 Windows 10 22H2 或 11)')),
      }),
      output === 'ble' ? h(Field, {
        label: '蓝牙设备',
        hintId: 'abb-ble-hint',
        hint: '新电脑请先在 Windows「设置 → 蓝牙和设备 → 添加设备」配对。PIN 只在 Windows 输入。设备需要支持 BLE 的固件。',
        control: h('div', { className: 'abb-inline' },
          h('input', { className: 'abb-input', value: draft?.bleAddress || '', placeholder: 'AA:BB:CC:DD:EE:FF',
            maxLength: 17, spellCheck: false, autoComplete: 'off', disabled: pending,
            'aria-label': '开发板蓝牙地址', 'aria-describedby': 'abb-ble-hint',
            onChange: (e) => update('bleAddress', e.target.value) }),
          h('button', { type: 'button', className: 'abb-btn', disabled: pending || !bleSupported,
            onClick: detectBluetooth }, scanning ? '扫描中…' : '扫描设备')),
        extra: h('div', { className: 'abb-portlist', 'aria-live': 'polite' },
          h('div', { className: 'abb-hint' }, '扫描使用下方填写的 Python，不会保存设置。缺少依赖时，在项目目录用该 Python 运行 -m pip install -r host/requirements-ble.txt。'),
          bleScan?.error ? h('div', { className: 'abb-hint abb-hint--error' }, bleScan.error) : null,
          bleScan && !bleScan.error && !bleScan.devices.length
            ? h('div', { className: 'abb-hint' }, '未发现设备。确认开发板已上电且未被其他电脑或桥接连接；也可手动填写地址。') : null,
          (bleScan?.devices || []).map((device) => h('button', { key: device.address, type: 'button', className: 'abb-chip',
            disabled: pending, 'aria-pressed': (draft?.bleAddress || '').trim().toUpperCase() === device.address,
            onClick: () => update('bleAddress', device.address) }, device.name,
            h('span', { className: 'abb-chip__sub' }, device.address)))),
      }) : null,
      output === 'usb' ? h(Field, {
        label: '串口',
        hint: '桥接以 115200 波特率打开所选串口。',
        control: h('div', { className: 'abb-inline' },
          h('input', {
            className: 'abb-input', value: (draft && draft.comPort) || '', placeholder: '例如 COM7',
            spellCheck: false, list: 'abb-port-list', autoComplete: 'off', disabled: pending,
            'aria-label': 'USB 串口',
            onChange: (e) => update('comPort', e.target.value),
          }),
          h('button', { type: 'button', className: 'abb-btn', disabled: pending, onClick: detect }, '检测串口')),
        extra: ports !== null || portsError
          ? h('div', { className: 'abb-portlist' },
            portsError ? h('div', { className: 'abb-hint abb-hint--error' }, portsError) : null,
            (ports || []).map((p) => h('button', {
              key: p.device, type: 'button', className: 'abb-chip', disabled: pending,
              onClick: () => update('comPort', p.device),
            }, p.device, p.description ? h('span', { className: 'abb-chip__sub' }, p.description) : null)),
            !portsError && ports && !ports.length ? h('div', { className: 'abb-hint' }, '没有检测到串口设备') : null)
          : null,
      }) : null,
      h(Field, {
        label: '待推送卡 · Git 仓库',
        hint: '使用支持此卡的固件时，当前分支有待推送提交才会显示在屏幕首页第三槽。填本机仓库根目录的绝对路径，留空关闭。仅比较本地上游记录，不拉取、不推送。桥接已启用时，保存改动会自动重启桥接。',
        hintId: 'abb-git-watch-hint',
        control: h('input', {
          className: 'abb-input abb-input--wide', value: (draft || config || {}).gitWatchDir || '',
          placeholder: 'D:\\Projects\\my-repo', spellCheck: false, autoComplete: 'off', disabled: pending,
          'aria-label': '待推送卡 · Git 仓库', 'aria-describedby': 'abb-git-watch-hint',
          onChange: (e) => update('gitWatchDir', e.target.value),
        }),
      }),
      h(AirCityField, {
        store, t, active, city: (airChanged ? draft?.airCity : config.airCity) ?? null, changed: airChanged, pending,
        onChoose: city => { update('airCity', city); setAirChanged(true); },
      }),
      h(Field, {
        label: '诊断日志',
        hint: '把桥接实际发送的帧打印到下方日志，排查协议时再打开。',
        control: h(Switch, { checked: !!(draft && draft.diagnostics), disabled: pending, onChange: (v) => update('diagnostics', v), label: '诊断日志' }),
      }),
      h(Field, {
        label: 'Python 命令',
        hint: '默认直接写 python；如果找不到，填写完整路径，例如 C:\\Python314\\python.exe。',
        control: h('input', {
          className: 'abb-input abb-input--wide', value: (draft && draft.python) || '', spellCheck: false,
          placeholder: 'python', autoComplete: 'off', disabled: pending,
          onChange: (e) => update('python', e.target.value),
        }),
      })),

    ports && ports.length ? h('datalist', { id: 'abb-port-list' },
      ports.map((p) => h('option', { key: p.device, value: p.device }))) : null,

    h('div', { className: 'abb-actions' },
      h('button', { type: 'button', className: 'abb-btn abb-btn--primary', disabled: pending || !dirty, onClick: submit },
        t(busy ? 'savePending' : dirty ? 'save' : 'saved')),
      h('button', { type: 'button', className: 'abb-btn', disabled: pending || dirty || !config.enabled, onClick: restartBridge }, '重启桥接'),
      dirty ? h('span', { className: 'abb-hint' }, '有未保存的修改') : null),

    h('div', { role: 'status' }, message ? h('div', { className: 'abb-alert abb-alert--' + message.kind }, message.text) : null),
    externalHint ? h('div', { className: 'abb-alert abb-alert--warn' }, externalHint)
      : status?.message && status.message !== (message && message.text)
        ? h('div', { className: 'abb-alert abb-alert--warn' }, status.message) : null,
    snap.error ? h('div', { className: 'abb-alert abb-alert--error', role: 'alert' }, '读取状态失败：' + snap.error) : null,

    h('details', {
      className: 'abb-logbox', open: logOpen,
      onToggle: (e) => setLogOpen(!!(e.currentTarget && e.currentTarget.open)),
    },
      h('summary', { className: 'abb-logbox__head' },
        h('span', null, '桥接日志'),
        h('span', { className: 'abb-hint' }, logText ? logText.split('\n').length + ' 行' : '暂无输出')),
      h('pre', { className: 'abb-log', ref: logRef }, logText || '（桥接还没有输出）')),

    h('footer', { className: 'abb-foot' },
      h('span', null, '配置：' + ((status && status.configPath) || '—')),
      h('span', null, 'v' + ((status && status.version) || '—') + ' · 端口 ' + ((status && status.port) || '—'))));
}

function elapsed(startedAt) {
  const seconds = Math.max(0, Math.round((Date.now() - startedAt) / 1000));
  if (seconds < 60) return seconds + ' 秒';
  const minutes = Math.floor(seconds / 60);
  if (minutes < 60) return minutes + ' 分钟';
  const hours = Math.floor(minutes / 60);
  return hours + ' 小时 ' + (minutes % 60) + ' 分';
}

/* ----------------------------------------------------------------- plugin */

return {
  inject: ['slots', 'connection', 'locale'],
  apply(ctx) {
    const slots = ctx.get('slots');
    const connection = ctx.get('connection');
    const locale = ctx.get('locale');
    if (!slots || !connection || typeof connection.rpc?.call !== 'function' || !locale) {
      throw new Error('Agent-Desk requires slots, connection and locale services');
    }
    const airNamespace = 'agent-buddy-air-city';
    ctx.effect(() => locale.register(airNamespace, AIR_LOCALES));
    const airLocale = {
      subscribe: fn => locale.subscribe(fn),
      snapshot: () => locale.getSnapshot(),
      t: locale.bind(airNamespace),
    };
    const store = makeStore(connection);
    if (!document.querySelector('style[data-plugin-css="' + CSS_ID + '"]')) {
      ctx.effect(() => {
        const tag = document.createElement('style');
        tag.setAttribute('data-plugin-css', CSS_ID);
        tag.textContent = typeof CSS_TEXT === 'string' ? CSS_TEXT : '';
        document.head.appendChild(tag);
        return () => { tag.remove(); };
      });
    }
    slots.inject('settings.section', () => slots.register({
      name: 'settings.section', id: 'agent-buddy-bridge', order: 46, label: 'Agent-Desk',
    }, () => h(BridgeSection, { store, airLocale })));
    slots.inject('settings.section.icon', () => slots.register({
      name: 'settings.section.icon', id: 'agent-buddy-bridge',
    }, (props) => h(SectionIcon, { size: props && props.size })));
  },
};
