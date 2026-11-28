import { api, requestId } from './api.js';

const $ = (selector, root = document) => root.querySelector(selector);
const page = $('#page');
const titles = { home: '设备总览', plants: '植物管理', irrigation: '灌溉控制', history: '灌溉历史', settings: '系统设置' };
const phaseNames = {
  idle: '空闲', preparing: '保存灌溉预留', awaiting_start: '等待启动',
  running: '灌溉运行中', stopping: '等待停泵确认', settling: '正在可靠结算',
};
const resultNames = { completed: '已完成', stopped: '已停止', failed: '执行失败', unknown: '用水结果未知' };
const bootNames = {
  ready: '服务就绪', waiting_for_pumps: '等待停泵确认', initializing: '正在初始化',
  storage_unavailable: '存储不可用', accounting_binding_conflict: '分区与额度账本冲突',
};
const faultNames = {
  none: '无故障锁定', unknown_delivery: '中断后用水量未知', device: '设备故障',
  excess_delivery: '用水量超出预留', accounting_overflow: '额度账本溢出', identity_exhausted: '执行编号用尽',
};
const readingNames = {
  valid: '有效', missing: '缺测', acquisition_failed: '采集失败', invalid: '读数无效',
  uncalibrated: '未标定', out_of_range: '超出标定范围', stale: '已过期',
};
const errors = {
  connection_lost: '无法连接模拟服务', invalid_response: '服务响应无法读取', busy: '设备正在执行或结算，当前请求未受理',
  single_limit: '目标水量超过该分区的单次限额', daily_limit: '目标水量超过该分区的当日剩余额度',
  duration: '目标水量换算出的时长超出水泵运行范围', invalid_request: '请求参数无效',
  fault_locked: '设备处于故障锁定状态', critical_state: '关键运行状态尚未就绪',
  save_failed: '关键数据保存失败', not_ready: '该分区尚未满足灌溉条件',
  invalid_time: '当前时间或额度日期未通过校验', crosses_midnight: '计划灌溉将跨过本地午夜',
  capacity: '请求凭据暂时已满，请稍后再试', request_conflict: '该请求编号的参数与原请求冲突',
  action_unavailable: '当前状态无法执行此操作，请确认停泵及结算状态',
  configuration_unavailable: '无法读取生效配置', history_read_failed: '无法读取灌溉记录',
  invalid_intervals: '采集或刷新间隔超出可设置范围', invalid_sensor_inputs: '模拟输入超出有效范围',
};
const sources = { manual: '手动', scheduled: '定时', smart: '智能' };
const stopReasons = { planned: '计划结束', manual: '人工停止', maximum_duration: '达到最长时限',
  clock_fault: '时钟异常', device_fault: '设备故障', interrupted: '执行中断', none: '未记录原因' };
const autoModes = { off: '关闭', scheduled: '定时', smart: '智能' };
const retryWindowMs = 600000;
let route = '';
let pageVersion = 0;
let status;
let irrigation;
let plants = [];
let zones = [];
let refreshTimer;
let statusTimer;
let statusPolling = false;
let stopPending = false;
let automaticAction = '';
let historyCursor = null;
const tracked = restoreRequests();

function restoreRequests() {
  try {
    const saved = JSON.parse(sessionStorage.getItem('planthub-requests') ?? '[]');
    return new Map(saved.filter(([, item]) => item?.body && mayRetry(item))
      .map(([zone, item]) => [zone, { ...item, sending: false, checking: false }]));
  } catch {
    return new Map();
  }
}

function mayRetry(item) {
  const age = Date.now() - item.sentAt;
  return age >= 0 && age < retryWindowMs;
}

function rememberRequests() {
  try {
    sessionStorage.setItem('planthub-requests', JSON.stringify([...tracked]));
  } catch {
    // 浏览器限制会话存储时，在当前页面保留请求。
  }
}

const safe = value => String(value).replace(/[&<>"']/g, c =>
  ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[c]);
const enumText = (map, key) => safe(map[key] ?? key ?? '—');
const display = (value, suffix = '') => value == null ? '—' : safe(value) + suffix;
const fixed = (value, digits) => value == null ? '—' : Number(value).toFixed(digits);
const stamp = value => value == null ? '无采样时间' : new Date(value * 1000).toLocaleString('zh-CN', { hour12: false });
const icon = name => `<svg aria-hidden="true"><use href="#${name}-icon"></use></svg>`;
const badge = (label, tone = 'neutral') => `<span class="badge" data-tone="${tone}">${label}</span>`;
const detail = (label, value) => `<div><dt>${label}</dt><dd>${value}</dd></div>`;
const heading = (name, description, extra = '') => `<div class="heading"><div><h1>${name}</h1>${description ? `<p class="description">${description}</p>` : ''}</div>${extra}</div>`;
const zoneName = id => zones.find(zone => zone.id === id)?.name ?? `分区 #${id}`;

function feedback(element, message, tone = 'ok') {
  if (!element) return;
  element.hidden = !message;
  if (element.textContent !== message) element.textContent = message;
  element.dataset.tone = tone;
}

function explain(error) {
  return errors[error.message] ?? `操作失败（${error.message}）`;
}

function autoText() {
  if (!irrigation || !status) return '—';
  if (irrigation.automaticPaused) return '全局自动已暂停';
  return status.automaticConfigured ? '已配置自动灌溉' : '各分区自动模式已关闭';
}

function updateStatusViews() {
  const connection = $('#connection');
  connection.textContent = '本机在线';
  connection.dataset.tone = 'ok';
  $('#simulation-mark').hidden = status.mode !== 'simulation';
  $('#footer-mode').textContent = status.mode === 'simulation' ? 'Windows 模拟设备 · 无物理输出' : '';
  $('#stop-all').disabled = stopPending;
  if ($('#summary')) {
    const device = status.bootStatus === 'ready' && irrigation.phase !== 'idle'
      ? enumText(phaseNames, irrigation.phase) : enumText(bootNames, status.bootStatus);
    const locked = irrigation.fault !== 'none' ? ' · 故障锁定' : '';
    $('#summary').innerHTML = `
      <div class="summary-group"><span class="muted">设备状态</span><strong>${device}${locked}</strong></div>
      <div class="summary-group"><span class="muted">自动灌溉</span><strong>${autoText()}</strong></div>
      <div class="summary-group"><span class="muted">今日已结算用水</span><strong>${display(status.todayUsedMl, ' mL')}</strong></div>
      <a class="button secondary" href="#history">查看记录</a>`;
  }
  if ($('#execution')) renderExecution();
}

async function pollStatus() {
  clearTimeout(statusTimer);
  if (statusPolling) return;
  statusPolling = true;
  try {
    [status, irrigation] = await Promise.all([api('/status'), api('/irrigation/status')]);
    if (stopPending && irrigation.automaticPaused && irrigation.pumpsVerifiedOff &&
        irrigation.phase === 'idle' && irrigation.stateReliable) {
      stopPending = false;
      feedback($('#global-feedback'), '灌溉已停止，自动灌溉已暂停。');
    } else if (stopPending && irrigation.runtimeSaveFailed) {
      feedback($('#global-feedback'), '模拟泵停机处理中，结算未保存，服务将继续尝试保存。', 'error');
    } else if (stopPending && status.bootStatus !== 'ready') {
      stopPending = false;
      feedback($('#global-feedback'), '已发出停止指令，关键状态尚未就绪，请查看诊断。', 'warn');
    }
    updateStatusViews();
    if (automaticAction === 'resume' && !irrigation.automaticPaused ||
        automaticAction === 'unlock' && irrigation.fault === 'none') {
      feedback($('#execution-feedback'), automaticAction === 'resume' ? '已恢复自动灌溉。' : '故障锁定已解除。');
      automaticAction = '';
    } else if (automaticAction && irrigation.runtimeSaveFailed) {
      feedback($('#execution-feedback'), '关键状态保存失败，等待服务重试。', 'error');
    }
    if (route === 'irrigation') await observeRequests();
  } catch (error) {
    const connection = $('#connection');
    connection.textContent = '连接断开';
    connection.dataset.tone = 'error';
    if (stopPending) feedback($('#global-feedback'), '连接中断，暂时无法确认已停泵或保存状态。', 'warn');
  } finally {
    statusPolling = false;
    const delay = route === 'irrigation' || stopPending ? 600 : (status?.dashboardRefreshMs ?? 5000);
    statusTimer = setTimeout(pollStatus, delay);
  }
}

function home() {
  page.innerHTML = heading(titles.home, '环境监测与两盆植物的实时状态', '<span id="air-sample" class="muted"></span>') +
    '<div id="metrics" class="grid metrics"></div><section class="section"><h2>我的植物</h2>' +
    '<div id="plant-readings" class="grid"></div></section><section class="section"><h2>灌溉概览</h2>' +
    '<div id="summary" class="card summary" aria-live="polite">正在读取设备状态…</div></section>' +
    '<p id="monitor-feedback" class="feedback" hidden></p>';
  if (status && irrigation) updateStatusViews();
}

async function refreshMonitoring(version) {
  try {
    const [latest, configuredPlants, configuredZones] = await Promise.all([
      api('/monitoring/latest'), api('/plants'), api('/zones'),
    ]);
    if (version !== pageVersion) return;
    plants = configuredPlants;
    zones = configuredZones;
    const air = latest.air;
    const metrics = [
      ['temp', '空气温度', air?.temperatureC, 1, '°C'],
      ['drop', '相对湿度', air?.humidityPercent, 1, '%'],
      ['air', '空气 VPD', air?.vpdKPa, 2, 'kPa'],
    ];
    $('#metrics').innerHTML = metrics.map(([symbol, label, value, digits, unit]) => `
      <article class="card metric"><div class="metric-icon">${icon(symbol)}</div><div>
      <span class="muted">${label}</span><strong class="metric-value">${fixed(value, digits)}<small>${unit}</small></strong>
      </div></article>`).join('');
    $('#air-sample').textContent = `${readingNames[air?.status ?? 'missing']} · ${stamp(air?.sampledAtUtcSeconds)}`;
    $('#plant-readings').innerHTML = plants.map(plant => {
      const reading = latest.soil.find(row => row.sensorId === plant.soilSensorId);
      const moisture = reading?.relativeMoisturePercent;
      const valid = reading?.status === 'valid';
      return `<article class="card"><div class="card-title"><img alt="" src="/plant.svg">
        <div><h3>${safe(plant.name)}</h3><p class="description">${plant.zoneId == null ? '未关联分区' : safe(zoneName(plant.zoneId))}</p></div>
        ${badge(enumText(readingNames, reading?.status ?? 'missing'), valid ? 'ok' : 'warn')}</div>
        <div class="stat-row"><span class="muted">土壤相对湿度</span><strong class="reading">${fixed(moisture, 0)}<small>%</small></strong></div>
        ${moisture == null ? '' : `<progress max="100" value="${moisture}" aria-label="土壤相对湿度指数"></progress>`}
        <p class="description">${stamp(reading?.sampledAtUtcSeconds)}</p>
        <div class="actions"><a class="button secondary" href="#plants">查看配置</a>
        ${plant.zoneId == null ? '' : `<a class="button" href="#irrigation/${plant.zoneId}">手动灌溉</a>`}</div>
        </article>`;
    }).join('') || '<p class="muted">暂无配置的植物。</p>';
    feedback($('#monitor-feedback'), '');
  } catch (error) {
    if (version === pageVersion) feedback($('#monitor-feedback'), explain(error), 'error');
  } finally {
    if (version === pageVersion) refreshTimer = setTimeout(() => refreshMonitoring(version), status?.dashboardRefreshMs ?? 5000);
  }
}

function renderPlants() {
  page.innerHTML = heading(titles.plants, status?.mode === 'simulation' ? '当前绑定与模拟标定参数' : '当前绑定与标定参数') +
    `<div class="grid">${plants.map(plant => `<article class="card"><div class="card-title">
      <img alt="" src="/plant.svg"><h3>${safe(plant.name)}</h3>${badge(plant.enabled ? '已启用' : '已停用', plant.enabled ? 'ok' : 'neutral')}</div>
      <dl>${detail('探头逻辑通道', display(plant.sensorChannel))}
      ${detail('关联分区', plant.zoneId == null ? '—' : safe(zoneName(plant.zoneId)))}
      ${detail('干点', display(plant.dryRaw, ' ADC'))}${detail('湿点', display(plant.wetRaw, ' ADC'))}</dl>
      </article>`).join('') || '<p class="muted">暂无配置的植物。</p>'}</div>
      <p class="description section">新增、绑定编辑和标定工具将在后续阶段提供。</p>`;
}

function irrigationPage(selected) {
  page.innerHTML = heading(titles.irrigation, '选择分区和目标水量，观察运行与结算。') +
    `<section id="execution" class="card" aria-label="执行状态"></section><section class="section"><h2>手动灌溉</h2>
      <div class="grid">${zones.map(zone => {
    const linked = plants.filter(plant => plant.zoneId === zone.id).map(plant => plant.name).join('、');
    return `<form class="card irrigation-form" data-zone="${zone.id}">
      <div class="card-title"><div><h3>${safe(zone.name)}</h3><p class="description">${safe(linked || '暂无关联植物')} · 通道 ${display(zone.pumpChannel)}</p></div>
      ${badge('自动' + enumText(autoModes, zone.autoMode))}</div>
      <p class="description">单次 ${display(zone.singleLimitMl, ' mL')} · 每日 ${display(zone.dailyLimitMl, ' mL')} · 流量 ${display(zone.flowMlPerMin, ' mL/min')}</p>
      <label class="section">目标水量 (mL)<input name="dose" type="number" min="1" max="4294967295" step="1" required></label>
      <div class="actions"><button type="submit">开始手动灌溉</button><button type="button" class="secondary retry" hidden>重试原请求</button></div>
      <p class="feedback request-feedback" role="status" hidden></p></form>`;
  }).join('') || '<p class="muted">暂无配置的灌溉分区。</p>'}</div></section>`;
  for (const form of page.querySelectorAll('.irrigation-form')) {
    const zone = Number(form.dataset.zone);
    const item = tracked.get(zone);
    if (item) form.elements.dose.value = item.body.targetVolumeMl;
    form.addEventListener('submit', event => {
      event.preventDefault();
      const pending = tracked.get(zone);
      if (pending && !pending.finished) return;
      const body = { requestId: requestId(), zoneId: zone, targetVolumeMl: Number(form.elements.dose.value) };
      const next = { body, sentAt: Date.now(), message: '正在提交请求…', tone: 'ok' };
      tracked.set(zone, next);
      sendRequest(zone, next);
    });
    $('.retry', form).addEventListener('click', () => {
      const current = tracked.get(zone);
      if (current && !current.checking && !current.sending && mayRetry(current)) sendRequest(zone, current);
    });
    if (Number(selected) === zone) form.elements.dose.focus();
    renderRequest(zone);
  }
  $('#execution').innerHTML = `<div class="summary" id="execution-state" aria-live="polite"></div>
    <div class="actions"><button class="secondary" id="resume" hidden>恢复自动灌溉</button>
    <button class="secondary" id="unlock" hidden>解除故障锁定</button></div>
    <p class="feedback" id="execution-feedback" role="status" hidden></p>`;
  $('#resume').addEventListener('click', () => action('resume', '已请求恢复自动，等待状态保存。'));
  $('#unlock').addEventListener('click', () => action('unlock', '已请求解除故障锁定，等待状态保存。'));
  renderExecution();
  void observeRequests();
}

async function action(path, message) {
  const output = $('#execution-feedback');
  try {
    await api('/irrigation/' + path, 'POST', {});
    automaticAction = path;
    feedback(output, message);
    void pollStatus();
  } catch (error) {
    feedback(output, explain(error), 'error');
  }
}

function renderExecution() {
  const holder = $('#execution-state');
  if (!holder || !irrigation) return;
  const { phase, active, fault, automaticPaused, pumpsVerifiedOff, stateReliable, runtimeSaveFailed } = irrigation;
  holder.innerHTML = `<div class="summary-group"><span class="muted">执行状态</span>
    <strong>${enumText(phaseNames, phase)}</strong>${active ? `<p class="description">${safe(zoneName(active.zoneId))} · 目标 ${active.targetVolumeMl} mL</p>` : ''}</div>
    <div class="summary-group"><span class="muted">剩余时间</span><strong>${active?.remainingMs == null ? '—' : display(Math.ceil(active.remainingMs / 1000), ' 秒')}</strong></div>
    <div class="summary-group"><span class="muted">自动与故障</span><strong>${autoText()}</strong>
    <p class="description">${enumText(faultNames, fault)}${runtimeSaveFailed ? ' · 关键状态保存失败' : ''}</p></div>`;
  const canAct = phase === 'idle' && pumpsVerifiedOff && stateReliable && status?.bootStatus === 'ready';
  $('#resume').hidden = !automaticPaused;
  $('#resume').disabled = !canAct || fault !== 'none';
  $('#unlock').hidden = fault === 'none';
  $('#unlock').disabled = !canAct;
}

function renderRequest(zone) {
  const form = $(`.irrigation-form[data-zone="${zone}"]`);
  if (!form) return;
  const item = tracked.get(zone);
  form.elements.dose.disabled = !!item && !item.finished;
  $('button[type="submit"]', form).disabled = form.elements.dose.disabled;
  $('.retry', form).hidden = !item?.retry || !mayRetry(item);
  feedback($('.request-feedback', form), item?.message ?? '', item?.tone);
}

function applyReceipt(item, receipt) {
  item.retry = false;
  item.finished = receipt.stage === 'ended';
  item.message = item.finished ? `结算结果 · ${resultNames[receipt.result] ?? '未知'}`
    : receipt.stage === 'accepted' ? '请求已受理，等待执行与结算。' : '正在执行或结算。';
  item.tone = receipt.result === 'failed' || receipt.result === 'unknown' ? 'warn' : 'ok';
}

async function sendRequest(zone, item) {
  item.retry = false;
  item.sending = true;
  rememberRequests();
  renderRequest(zone);
  try {
    applyReceipt(item, await api('/irrigation/requests', 'POST', item.body));
  } catch (error) {
    item.retry = !error.status;
    item.finished = !item.retry;
    item.message = item.retry ? '未确认服务是否受理。可查询状态或使用原参数重试。' : explain(error);
    item.tone = item.retry ? 'warn' : 'error';
  } finally {
    item.sending = false;
    rememberRequests();
    renderRequest(zone);
  }
}

async function observeRequests() {
  await Promise.all([...tracked].map(async ([zone, item]) => {
    if (item.finished || item.sending || item.checking) return;
    item.checking = true;
    try {
      const receipt = await api('/irrigation/requests?requestId=' + item.body.requestId);
      if (!item.sending) applyReceipt(item, receipt);
    } catch (error) {
      if (item.sending) return;
      if (!mayRetry(item) && error.status === 404) {
        item.finished = true;
        item.retry = false;
        item.message = '无法再次查询原请求，请通过历史核对后再决定是否提交。';
        item.tone = 'warn';
      } else if (error.status === 404) {
        item.retry = true;
        item.message = '未查询到原请求。可使用原编号及剂量重试。';
        item.tone = 'warn';
      }
    } finally {
      item.checking = false;
      rememberRequests();
      renderRequest(zone);
    }
  }));
}

async function historyPage(version, older = false) {
  const data = await api('/history/irrigation' + (older ? '?beforeExecutionId=' + historyCursor : ''));
  if (version !== pageVersion) return;
  historyCursor = data.nextBeforeExecutionId;
  const rows = data.records.map(row => `<tr><td>${row.startedAtUtcSeconds == null ? '未记录' : stamp(row.startedAtUtcSeconds)}</td>
    <td>${safe(zoneName(row.zoneId))}</td><td>${enumText(sources, row.source)}</td><td>${row.targetVolumeMl} mL</td>
    <td>${enumText(resultNames, row.result)} · ${enumText(stopReasons, row.stopReason)}</td>
    <td>${row.estimatedVolumeMl == null ? '未知' : fixed(row.estimatedVolumeMl, 2) + ' mL'}</td></tr>`).join('');
  page.innerHTML = heading(titles.history, '可靠结算后生成的真实记录。',
    '<button type="button" id="latest-history" class="secondary">刷新最新记录</button>') +
    `<div class="card table-wrap">${rows ? `<table><thead><tr><th>开始时间</th><th>分区</th><th>来源</th>
    <th>目标水量</th><th>结果</th><th>估算水量</th></tr></thead><tbody>${rows}</tbody></table>` :
    '<p class="muted">暂无灌溉记录。执行并结算一次灌溉后，记录会出现在这里。</p>'}</div>
    <div class="actions">${historyCursor ? '<button type="button" class="secondary" id="older-history">较早记录</button>' : ''}</div>
    <p id="history-feedback" class="feedback" role="status" hidden></p><p class="description section">环境曲线和 CSV 导出将在后续阶段提供。</p>`;
  const load = older => historyPage(version, older).catch(error => feedback($('#history-feedback'), explain(error), 'error'));
  $('#latest-history').addEventListener('click', () => load(false));
  $('#older-history')?.addEventListener('click', () => load(true));
}

async function settingsPage(version) {
  const [settings, diagnostics, device] = await Promise.all([
    api('/settings').catch(error => ({ error })), api('/diagnostics'), api('/status'),
  ]);
  const inputs = device.mode === 'simulation' ? await api('/simulation/sensors') : null;
  if (version !== pageVersion) return;
  const hhmm = minutes => `${String(Math.floor(minutes / 60)).padStart(2, '0')}:${String(minutes % 60).padStart(2, '0')}`;
  page.innerHTML = heading(titles.settings, '采集、界面刷新和服务诊断') +
    `<div class="grid">${settings.error ? `<section class="card"><h2>采集与刷新</h2>
    <p class="description">${safe(explain(settings.error))}</p></section>` :
    `<form class="card" id="system-form"><h2>采集与刷新</h2><div class="grid">
    <label>采集间隔 (秒)<input name="sample" type="number" min="1" max="300" required value="${settings.sampleIntervalMs / 1000}"></label>
    <label>首页刷新 (秒)<input name="refresh" type="number" min="1" max="60" required value="${settings.dashboardRefreshMs / 1000}"></label></div>
    <div class="actions"><button>保存设置</button></div><p class="feedback" role="status" hidden></p></form>`}
    <section class="card"><h2>服务诊断</h2><dl>
    ${detail('固定时区偏移', display(settings.utcOffsetMinutes, ' 分钟'))}
    ${detail('自动灌溉时段', settings.error ? '—' : settings.autoWindowEnabled ? `${hhmm(settings.autoStartMinute)}–${hhmm(settings.autoEndMinute)}` : '全天')}
    ${detail('配置存储', diagnostics.configurationStorage === 'loaded' ? '已加载' : safe(diagnostics.configurationStorage))}
    ${detail('关键状态存储', diagnostics.runtimeStorage === 'loaded' ? '已加载' : safe(diagnostics.runtimeStorage))}
    ${detail('关键状态保存', diagnostics.runtimeSaveFailed ? '失败' : '无错误')}
    ${detail('历史写入', diagnostics.irrigationHistoryWriteFailed || diagnostics.monitoringHistoryWriteFailed ? '出现错误' : '无错误')}
    </dl></section></div>`;
  const system = $('#system-form');
  system?.addEventListener('submit', event => {
    event.preventDefault();
    const data = new FormData(system);
    saveForm(system, '/settings', { sampleIntervalMs: Number(data.get('sample')) * 1000,
      dashboardRefreshMs: Number(data.get('refresh')) * 1000 }, '配置已保存。');
  });
  if (inputs) addSimulatorForm(inputs);
}

function addSimulatorForm(input) {
  const statusMenu = (key, value) => `<select name="${key}">${Object.entries({
    success: '正常', missing: '缺测', failed: '失败',
  }).map(([id, label]) => `<option value="${id}"${value === id ? ' selected' : ''}>${label}</option>`).join('')}</select>`;
  page.insertAdjacentHTML('beforeend', `<form class="card section" id="simulation-form"><h2>模拟传感器</h2>
    <p class="description">输入会在下次采样时生效。重启后恢复示例输入。</p>
    <div class="grid section">
    <label>土壤通道 1 (%)
      <input name="soil1Percent" type="number" min="0" max="100" required value="${input.soil1Percent}"></label>
    <label>通道 1 采集状态${statusMenu('soil1Status', input.soil1Status)}</label>
    <label>土壤通道 2 (%)
      <input name="soil2Percent" type="number" min="0" max="100" required value="${input.soil2Percent}"></label>
    <label>通道 2 采集状态${statusMenu('soil2Status', input.soil2Status)}</label>
    <label>空气温度 (°C)<input name="temperature" type="number" min="-40" max="60" step=".1" required value="${input.temperatureTenths / 10}"></label>
    <label>空气相对湿度 (%)<input name="humidity" type="number" min="0" max="100" step=".1" required value="${input.humidityTenths / 10}"></label>
    <label>空气采集状态${statusMenu('airStatus', input.airStatus)}</label></div>
    <div class="actions"><button>应用模拟输入</button></div><p class="feedback" role="status" hidden></p></form>`);
  const form = $('#simulation-form');
  form.addEventListener('submit', event => {
    event.preventDefault();
    const data = Object.fromEntries(new FormData(form));
    saveForm(form, '/simulation/sensors', {
      soil1Percent: Number(data.soil1Percent), soil2Percent: Number(data.soil2Percent),
      soil1Status: data.soil1Status, soil2Status: data.soil2Status, airStatus: data.airStatus,
      temperatureTenths: Math.round(Number(data.temperature) * 10), humidityTenths: Math.round(Number(data.humidity) * 10),
    }, '模拟输入已应用，等待下次采样。');
  });
}

async function saveForm(form, path, body, success) {
  const button = $('button', form);
  button.disabled = true;
  try {
    await api(path, 'PUT', body);
    feedback($('.feedback', form), success);
  } catch (error) {
    feedback($('.feedback', form), explain(error), 'error');
  } finally {
    button.disabled = false;
  }
}

async function navigate() {
  clearTimeout(refreshTimer);
  const [requested, selected] = location.hash.slice(1).split('/');
  route = Object.hasOwn(titles, requested) ? requested : 'home';
  const version = ++pageVersion;
  for (const link of document.querySelectorAll('.navigation a')) {
    if (link.getAttribute('href') === '#' + route) link.setAttribute('aria-current', 'page');
    else link.removeAttribute('aria-current');
  }
  if (route === 'home') {
    home();
    void refreshMonitoring(version);
    return;
  }
  page.innerHTML = heading(titles[route], '正在读取服务数据…');
  try {
    if (route === 'settings') {
      await settingsPage(version);
    } else {
      if (route === 'history') {
        zones = await api('/zones').catch(() => []);
        if (version === pageVersion) await historyPage(version);
        return;
      }
      const [configuredPlants, configuredZones] = await Promise.all([api('/plants'), api('/zones')]);
      if (version !== pageVersion) return;
      plants = configuredPlants;
      zones = configuredZones;
      if (route === 'plants') renderPlants();
      else irrigationPage(selected);
    }
  } catch (error) {
    if (version === pageVersion) {
      page.innerHTML = heading(titles[route]) + '<div class="card"><p id="page-error"></p><div class="actions"><button id="reload-page">重试读取</button></div></div>';
      $('#page-error').textContent = explain(error);
      $('#reload-page').addEventListener('click', navigate);
    }
  }
}

$('#stop-all').addEventListener('click', async () => {
  const output = $('#global-feedback');
  const button = $('#stop-all');
  button.disabled = true;
  try {
    await api('/irrigation/stop', 'POST', {});
    stopPending = true;
    feedback(output, '停止指令已发出，正在确认停泵并保存自动暂停状态。');
    void pollStatus();
  } catch (error) {
    button.disabled = false;
    feedback(output, explain(error), 'error');
  }
});
window.addEventListener('hashchange', () => { void navigate(); void pollStatus(); });
void navigate();
void pollStatus();
