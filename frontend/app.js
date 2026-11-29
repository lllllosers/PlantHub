import { api, requestId } from './api.js';
import { renderManagement, refreshPlantReadings, minuteToText, timeToMinute } from './management.js';

const $ = (selector, root = document) => root.querySelector(selector);
const page = $('#page');
const titles = { home: '阳台概览', plants: '植物管理', irrigation: '灌溉管理', history: '历史记录', settings: '系统设置' };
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
  invalid_fields: '请检查表单中的数值和必填项', invalid_auto_window: '允许时段的开始时间必须早于结束时间',
  invalid_utc_offset: '时区偏移必须在 −23:59 至 +23:59 之间',
  invalid_representative_sensor: '该探头仍是分区的代表探头。请先在分区规则中解除关联或更换探头',
  sensor_already_bound: '该探头已绑定其他植物', pump_already_bound: '该水泵已关联其他分区',
  duplicate_channel: '该通道已被占用', unavailable_channel: '所选通道不可用',
  unknown_soil_sensor: '仍有植物或分区关联该探头', unknown_pump: '仍有分区关联该水泵',
  unknown_zone: '仍有植物或分组关联该分区',
  accounting_binding: '该分区已有当日额度记录，当前不能删除或更改其水泵通道',
  invalid_soil_calibration: '干燥参考值和湿润参考值必须不同',
  invalid_pump_flow: '请填写有效的标定水量与时长',
  invalid_pump_limits: '最长运行时长必须大于或等于最短运行时长，两者都须为正数',
  invalid_schedule_minute: '请填写有效的定时时刻',
  duplicate_schedule_minute: '同一分区的定时时刻不能重复',
  invalid_dose_or_limit: '已填写的剂量和额度须为正数',
  too_few_group_members: '分组至少需要两个不同的分区', duplicate_group_member: '请移除重复的分区',
  missing_pump_calibration: '请先绑定水泵通道并标定流量', missing_pump_limits: '请先设置水泵运行时限',
  missing_dose_limits: '请先设置分区的单次与每日上限', no_enabled_plants: '分区至少需要一盆已启用的植物',
  too_short: '目标水量对应的时长短于水泵的最短有效时长', too_long: '目标水量对应的时长超过允许上限',
  invalid_moisture_threshold: '低湿度阈值须在 0 到 100% 之间', invalid_consecutive_count: '连续采样次数须为正整数',
  invalid_cooldown: '冷却时间须为正数', not_found: '该项目已被删除或当前不可用',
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
let stopSubmitting = false;
let automaticAction = '';
let historyCursor = null;
const tracked = restoreRequests();

function restoreRequests() {
  try {
    const saved = JSON.parse(sessionStorage.getItem('planthub-requests') ?? '[]');
    return new Map(saved.filter(([, item]) => item?.body && withinWallRetryWindow(item))
      .map(([zone, item]) => [zone, { ...item, sending: false, checking: false }]));
  } catch {
    return new Map();
  }
}

function withinWallRetryWindow(item) {
  const age = Date.now() - item.sentAt;
  return age >= 0 && age < retryWindowMs;
}

function mayRetry(item, device = status) {
  if (!withinWallRetryWindow(item)) return false;
  if (!Number.isInteger(item.sentUtcSeconds) || !Number.isInteger(device?.utcSeconds)) {
    return Date.now() - item.sentAt < retryWindowMs / 10;
  }
  const elapsed = (device.utcSeconds - item.sentUtcSeconds) * 1000;
  return elapsed >= 0 && elapsed + 1000 < retryWindowMs;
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
const stamp = value => value == null ? '无采样时间' :
  new Date((value + (status?.utcOffsetMinutes ?? 0) * 60) * 1000)
    .toLocaleString('zh-CN', { hour12: false, timeZone: 'UTC' });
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
  $('#stop-all').disabled = stopPending || stopSubmitting;
  $('.modal-stop').disabled = stopPending || stopSubmitting;
  if ($('#summary')) {
    const device = status.bootStatus === 'ready' && irrigation.phase !== 'idle'
      ? enumText(phaseNames, irrigation.phase) : enumText(bootNames, status.bootStatus);
    const locked = irrigation.fault !== 'none' ? ' · 故障锁定' : '';
    $('#summary').innerHTML = `
      <div class="summary-group"><span class="muted">设备状态</span><strong>${device}${locked}</strong></div>
      <div class="summary-group"><span class="muted">自动灌溉</span><strong>${autoText()}</strong></div>
      <div class="summary-group"><span class="muted">今日已用额度</span><strong>${display(status.todayUsedMl, ' mL')}</strong></div>
      ${irrigation.automaticPaused ? '<a class="button secondary" href="#irrigation">查看与恢复自动灌溉</a>' : ''}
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
      stopMessage('灌溉已停止，自动灌溉已暂停。');
    } else if (stopPending && irrigation.runtimeSaveFailed) {
      stopMessage('停止指令已提交，结算保存失败，服务将继续尝试保存。', 'error');
    } else if (stopPending && status.bootStatus !== 'ready') {
      stopPending = false;
      stopMessage('已发出停止指令，当前无法确认停止状态。', 'warn');
    }
    updateStatusViews();
    if (automaticAction === 'resume' && !irrigation.automaticPaused ||
        automaticAction === 'unlock' && irrigation.fault === 'none') {
      feedback($('#execution-feedback'), automaticAction === 'resume' ? '已恢复自动灌溉。' : '故障锁定已解除。');
      automaticAction = '';
    } else if (automaticAction && irrigation.runtimeSaveFailed) {
      feedback($('#execution-feedback'), '关键状态保存失败，等待服务重试。', 'error');
    }
    if (route === 'irrigation') {
      if ($('#irrigation-tab .quota')) {
        zones = await api('/zones');
        updateQuota();
      }
      await observeRequests();
    }
  } catch (error) {
    const connection = $('#connection');
    connection.textContent = '连接断开';
    connection.dataset.tone = 'error';
    if (stopPending) stopMessage('连接中断，暂时无法确认是否已停止。', 'warn');
  } finally {
    statusPolling = false;
    const delay = route === 'irrigation' || stopPending ? 600 : (status?.dashboardRefreshMs ?? 5000);
    statusTimer = setTimeout(pollStatus, delay);
  }
}

function home() {
  page.innerHTML = heading(titles.home, '看看阳台的环境、植物和灌溉情况。', '<span id="air-sample" class="muted"></span>') +
    '<div id="metrics" class="grid metrics"></div><section class="section"><h2>我的植物</h2>' +
    '<div id="plant-readings" class="grid"></div></section><section class="section"><h2>灌溉概览</h2>' +
    '<div id="summary" class="card summary" aria-live="polite">正在读取设备状态…</div></section>' +
    '<p id="monitor-feedback" class="feedback" hidden></p>';
  if (status && irrigation) updateStatusViews();
}

async function refreshMonitoring(version) {
  try {
    const [latest, configuredPlants, configuredZones, recent, device] = await Promise.all([
      api('/monitoring/latest'), api('/plants'), api('/zones'),
      api('/history/irrigation?latestPerZone=1').catch(() => ({ records: null })),
      status ?? api('/status'),
    ]);
    if (version !== pageVersion) return;
    status ??= device;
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
      <span class="muted" ${symbol === 'air' ? 'title="空气距离水汽饱和的程度，仅用于监测" tabindex="0"' : ''}>${label}</span><strong class="metric-value">${fixed(value, digits)}<small>${unit}</small></strong>
      </div></article>`).join('');
    $('#air-sample').textContent = `${readingNames[air?.status ?? 'missing']} · 最近有效 ${latest.lastValidAirUtcSeconds == null ? '—' : stamp(latest.lastValidAirUtcSeconds)}`;
    $('#plant-readings').innerHTML = plants.map(plant => {
      const reading = latest.soil.find(row => row.sensorId === plant.soilSensorId);
      const moisture = reading?.relativeMoisturePercent;
      const valid = reading?.status === 'valid';
      const zone = zones.find(zone => zone.id === plant.zoneId);
      const shared = zone && plants.filter(item => item.zoneId === zone.id).length > 1;
      const previous = recent.records?.find(record => record.zoneId === zone?.id);
      const readingStatus = plant.soilSensorId == null ? '未绑定探头' :
        plant.sensorChannel == null ? '未绑定通道' : enumText(readingNames, reading?.status ?? 'missing');
      return `<article class="card"><div class="card-title"><img alt="" src="/plant.svg">
        <div><h3>${safe(plant.name)}</h3><p class="description">${plant.enabled ? '已启用' : '已停用'} · ${plant.zoneId == null ? '未关联分区' : safe(zoneName(plant.zoneId))}</p></div>
        ${badge(readingStatus, valid ? 'ok' : 'warn')}</div>
        <div class="stat-row"><span class="muted">土壤相对湿度</span><strong class="reading">${fixed(moisture, 0)}<small>%</small></strong></div>
        ${moisture == null ? '' : `<progress max="100" value="${moisture}" aria-label="土壤相对湿度指数"></progress>`}
        <p class="description">${stamp(reading?.sampledAtUtcSeconds)}</p>
        ${zone ? `<p class="description">自动${enumText(autoModes, zone.autoMode)}
          ${zone.autoMode === 'smart' ? ' · 低于 ' + display(zone.rule.lowMoisturePercent, '%') : ''}
          · 分区今日已用额度 ${display(zone.usedMl, ' mL')}</p>
          <p class="description">分区最近灌溉 ${previous?.startedAtUtcSeconds != null ?
          stamp(previous.startedAtUtcSeconds) : recent.records == null ? '记录暂不可读' : previous ? '时间未知' : '暂无记录'}</p>` : ''}
        <div class="actions"><a class="button secondary" href="#plants/${plant.id}">植物详情</a>
        ${plant.zoneId == null ? '' : `<a class="button" href="#irrigation/${plant.zoneId}">${shared ? '浇灌整个分区' : '立即浇水'}</a>`}</div>
        </article>`;
    }).join('') || '<p class="muted">暂无配置的植物。</p>';
    feedback($('#monitor-feedback'), '');
  } catch (error) {
    if (version === pageVersion) feedback($('#monitor-feedback'), explain(error), 'error');
  } finally {
    if (version === pageVersion) refreshTimer = setTimeout(() => refreshMonitoring(version), status?.dashboardRefreshMs ?? 5000);
  }
}

const irrigationTabs = { manual: '手动灌溉', zones: '分区与规则', groups: '灌溉分组', pumps: '水泵管理' };

function managementActions() {
  return {
    explain,
    reading: key => readingNames[key] ?? '未知状态',
    notify: (message, tone) => feedback($('#operation-feedback'), message, tone),
    reload: async message => {
      await navigate();
      feedback($('#operation-feedback'), message);
    },
  };
}

function renderPlants(data, selected, version) {
  page.innerHTML = heading(titles.plants, '管理植物、土壤探头和灌溉分区的关联。') +
    '<p id="operation-feedback" class="feedback page-notice" role="status" hidden></p><section id="plants-list"></section><section id="probe-list"></section>';
  renderManagement($('#plants-list'), 'plants', data, managementActions());
  renderManagement($('#probe-list'), 'sensors', data, managementActions());
  if (/^[1-9]\d*$/.test(selected ?? '')) {
    const plant = $(`[data-plant-reading="${selected}"]`)?.closest('article');
    plant?.scrollIntoView({ block: 'center' });
    plant?.querySelector('button')?.focus({ preventScroll: true });
  }
  const update = async () => {
    try {
      const snapshot = await api('/monitoring/latest');
      if (version === pageVersion) refreshPlantReadings(data.plants, snapshot, key => readingNames[key] ?? '未知状态');
    } catch {
      // 顶部连接状态统一反馈，保留上次可见资料。
    } finally {
      if (version === pageVersion) refreshTimer = setTimeout(update, status?.dashboardRefreshMs ?? 5000);
    }
  };
  refreshTimer = setTimeout(update, status?.dashboardRefreshMs ?? 5000);
}

function irrigationPage(selected, data) {
  const tab = Object.hasOwn(irrigationTabs, selected) ? selected : 'manual';
  const links = Object.entries(irrigationTabs).map(([id, label]) => `<a class="button secondary" href="#irrigation/${id}"
    ${id === tab ? 'aria-current="page"' : ''}>${label}</a>`).join('');
  page.innerHTML = heading(titles.irrigation, '设置供水方式，查看执行和保护状态。') +
    `<section id="execution" class="card" aria-label="执行状态"><div class="summary" id="execution-state" aria-live="polite"></div>
    <div class="actions"><button class="secondary" id="resume" hidden>恢复自动灌溉</button>
    <button class="secondary" id="unlock" hidden>解除故障锁定</button></div>
    <p class="feedback" id="execution-feedback" role="status" hidden></p></section>
    <nav class="subnav" aria-label="灌溉功能">${links}</nav>
    <p id="operation-feedback" class="feedback page-notice" role="status" hidden></p>
    <section class="section" id="irrigation-tab"></section>`;
  $('#resume').addEventListener('click', () => action('resume', '已请求恢复自动，等待状态保存。'));
  $('#unlock').addEventListener('click', () => action('unlock', '已请求解除故障锁定，等待状态保存。'));
  const holder = $('#irrigation-tab');
  if (tab === 'manual') {
    holder.innerHTML = `<div class="grid">${zones.map(zone => manualCard(zone)).join('') ||
      '<p class="muted">暂无灌溉分区。请先配置水泵和分区。</p>'}</div>`;
  } else {
    const manager = document.createElement('div');
    holder.append(manager);
    renderManagement(manager, tab, data, managementActions());
    if (tab === 'groups') {
      holder.insertAdjacentHTML('beforeend', `<section class="section"><h2>启动分组灌溉</h2>
        <div class="grid">${data.groups.map(group => groupCard(group)).join('') ||
          '<p class="muted">创建分组后可依次灌溉多个分区。</p>'}</div></section>`);
    }
  }
  for (const form of page.querySelectorAll('.irrigation-form')) wireIrrigation(form, selected);
  renderExecution();
  void observeRequests();
  updateQuota();
}

function quotaText(zone) {
  return '已用 ' + display(zone.usedMl, ' mL') + ' · 预留 ' + display(zone.reservedMl, ' mL') +
    ' · 可用 ' + display(zone.remainingMl, ' mL');
}

function manualCard(zone) {
  const linked = plants.filter(plant => plant.zoneId === zone.id).map(plant => plant.name);
  const limit = Math.min(zone.singleLimitMl ?? 0, zone.dailyLimitMl ?? 0);
  const choices = [20, 50, 100].filter(dose => dose <= limit);
  if (!choices.length && limit > 0) choices.push(limit);
  return `<form class="card irrigation-form" data-key="${zone.id}" data-zone="${zone.id}">
    <div class="card-title"><div><h3>${safe(zone.name)}</h3><p class="description">${safe(linked.join('、') || '暂无关联植物')}
    · ${zone.pumpChannel == null ? '未绑定水泵通道' : '水泵通道 ' + zone.pumpChannel}</p></div>
    ${badge('自动' + enumText(autoModes, zone.autoMode))}</div>
    ${linked.length > 1 ? '<p class="description">本次灌溉将供水给整个分区。</p>' : ''}
    <p class="description">单次上限 ${display(zone.singleLimitMl, ' mL')} · 每日上限 ${display(zone.dailyLimitMl, ' mL')}</p>
    <p class="zone-details quota">${quotaText(zone)}</p>
    <label class="section">目标水量 (mL)<input name="dose" type="number" min="1" max="4294967295" step="1" required></label>
    <div class="dose-options">${choices.map(dose => `<button type="button" class="secondary quick-dose" data-dose="${dose}">${dose} mL</button>`).join('')}</div>
    ${executionFields('开始手动灌溉')}</form>`;
}

function groupCard(group) {
  return `<form class="card irrigation-form" data-key="group:${group.id}" data-group="${group.id}">
    <h3>${safe(group.name)}</h3><p class="description">按成员顺序依次运行。请填写各分区的目标水量。</p>
    <div class="grid section">${group.zoneIds.map((id, index) => `<label>${index + 1}. ${safe(zoneName(id))} (mL)
      <input name="dose" type="number" min="1" max="4294967295" step="1" required></label>`).join('')}</div>
    ${executionFields('开始分组灌溉')}</form>`;
}

function executionFields(label) {
  return `<p class="description estimate" role="status"></p><div class="actions"><button type="submit">${label}</button>
    <button type="button" class="secondary retry" hidden>重试原请求</button></div>
    <p class="feedback request-feedback" role="status" hidden></p>`;
}

function wireIrrigation(form, selected) {
  const key = form.dataset.group ? form.dataset.key : Number(form.dataset.key);
  const doseInputs = [...form.querySelectorAll('[name="dose"]')];
  const current = tracked.get(key);
  if (current) {
    const doses = current.body.orderedDosesMl ?? [current.body.targetVolumeMl];
    doseInputs.forEach((input, index) => { input.value = doses[index] ?? ''; });
  }
  const request = () => {
    const doses = doseInputs.map(input => Number(input.value));
    return form.dataset.group ? { groupId: Number(form.dataset.group), orderedDosesMl: doses } :
      { zoneId: key, targetVolumeMl: doses[0] };
  };
  const output = $('.estimate', form);
  let timer, version = 0;
  const preview = () => {
    clearTimeout(timer);
    const mine = ++version;
    if (!doseInputs.every(input => input.value && input.validity.valid)) {
      output.textContent = '';
      return;
    }
    timer = setTimeout(async () => {
      try {
        const result = await api('/irrigation/preview', 'POST', request());
        if (mine === version) output.textContent = '计划 ' + result.targetVolumeMl + ' mL · 预计运行 ' +
          Number((result.plannedDurationMs / 1000).toFixed(3)) + ' 秒';
      } catch (error) { if (mine === version) output.textContent = explain(error); }
    }, 160);
  };
  form.addEventListener('input', preview);
  form.querySelectorAll('.quick-dose').forEach(button => button.addEventListener('click', () => {
    doseInputs[0].value = button.dataset.dose;
    preview();
  }));
  form.addEventListener('submit', event => {
    event.preventDefault();
    const pending = tracked.get(key);
    if (pending && !pending.finished) return;
    const body = { requestId: requestId(), ...request() };
    const next = { body, sentAt: Date.now(), sentUtcSeconds: status?.utcSeconds, message: '正在提交请求…', tone: 'ok' };
    tracked.set(key, next);
    sendRequest(key, next);
  });
  $('.retry', form).addEventListener('click', async () => {
    const item = tracked.get(key);
    if (!item?.retry || item.checking || item.sending) return;
    try {
      const device = await api('/status');
      if (item.retry && !item.sending && mayRetry(item, device)) await sendRequest(key, item);
    } catch (error) {
      feedback($('.request-feedback', form), explain(error), 'error');
    }
  });
  if (Number(selected) === key) doseInputs[0].focus();
  renderRequest(key);
  preview();
}

function updateQuota() {
  if (!$('#irrigation-tab .quota')) return;
  for (const row of page.querySelectorAll('form[data-zone]')) {
    const zone = zones.find(entry => entry.id === Number(row.dataset.zone));
    if (zone) $('.quota', row).textContent = quotaText(zone);
  }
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
  const { phase, active, fault, automaticPaused, pumpsVerifiedOff, stateReliable, runtimeSaveFailed, group } = irrigation;
  holder.innerHTML = `<div class="summary-group"><span class="muted">执行状态</span>
    <strong>${enumText(phaseNames, phase)}</strong>${active ? `<p class="description">${safe(zoneName(active.zoneId))}
      · ${enumText(sources, active.source)} · 目标 ${active.targetVolumeMl} mL
      ${active.estimatedVolumeMl == null ? '' : ' · 目前估算 ' + Number(active.estimatedVolumeMl.toFixed(2)) + ' mL'}</p>` : ''}
      ${group ? `<p class="description" id="group-progress">分组第 ${group.memberIndex + 1} / ${group.memberCount} 个分区
      · 待执行 ${safe(group.zoneIds.slice(group.memberIndex + 1).map(zoneName).join('、') || '无')}</p>` : ''}</div>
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
  const form = $(`.irrigation-form[data-key="${CSS.escape(String(zone))}"]`);
  if (!form) return;
  const item = tracked.get(zone);
  const pending = !!item && !item.finished;
  form.querySelectorAll('[name="dose"], .quick-dose, button[type="submit"]').forEach(input => { input.disabled = pending; });
  $('.retry', form).hidden = !item?.retry || !mayRetry(item);
  feedback($('.request-feedback', form), item?.message ?? '', item?.tone);
}

function applyReceipt(item, receipt) {
  item.retry = false;
  item.finished = receipt.stage === 'ended';
  item.message = item.finished ? `结算结果 · ${resultNames[receipt.result] ?? '未知'}`
    : receipt.stage === 'accepted' ? '请求已受理，等待执行与结算。' : '正在执行或结算。';
  item.tone = receipt.result === 'failed' || receipt.result === 'unknown' ? 'warn' : 'ok';
  if (item.finished && item.body.groupId && receipt.result !== 'completed') {
    item.message += receipt.result === 'stopped' ? '。已取消未运行的成员。' :
      '。分组未执行完毕，已取消剩余成员。请查看已有灌溉记录。';
  }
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
  const [data, device] = await Promise.all([
    api('/history/irrigation' + (older ? '?beforeExecutionId=' + historyCursor : '')),
    status ?? api('/status'),
  ]);
  if (version !== pageVersion) return;
  status ??= device;
  historyCursor = data.nextBeforeExecutionId;
  const rows = data.records.map(row => `<tr><td>${row.startedAtUtcSeconds == null ? '未记录' : stamp(row.startedAtUtcSeconds)}</td>
    <td>${safe(zoneName(row.zoneId))}</td><td>${enumText(sources, row.source)}</td><td>${row.targetVolumeMl} mL</td>
    <td>${enumText(resultNames, row.result)} · ${enumText(stopReasons, row.stopReason)}</td>
    <td>${row.actualDurationMs == null ? '未知' : row.actualDurationMs / 1000 + ' 秒'}</td>
    <td>${row.estimatedVolumeMl == null ? '未知' : Number(row.estimatedVolumeMl.toFixed(2)) + ' mL'}</td></tr>`).join('');
  page.innerHTML = heading(titles.history, '可靠结算后生成的真实记录。',
    '<button type="button" id="latest-history" class="secondary">刷新最新记录</button>') +
    `<div class="card table-wrap">${rows ? `<table><thead><tr><th>开始时间</th><th>分区</th><th>灌溉方式</th>
    <th>目标水量</th><th>结果与结束原因</th><th>确认运行时长</th><th>估算水量</th></tr></thead><tbody>${rows}</tbody></table>` :
    '<p class="muted">暂无灌溉记录。执行并结算一次灌溉后，记录会出现在这里。</p>'}</div>
    <div class="actions">${historyCursor ? '<button type="button" class="secondary" id="older-history">较早记录</button>' : ''}</div>
    <p id="history-feedback" class="feedback" role="status" hidden></p><p class="description section">环境曲线和 CSV 导出将在后续阶段提供。</p>`;
  const load = older => historyPage(version, older).catch(error => feedback($('#history-feedback'), explain(error), 'error'));
  $('#latest-history').addEventListener('click', () => load(false));
  $('#older-history')?.addEventListener('click', () => load(true));
}

function offsetText(offset) {
  return 'UTC' + (offset < 0 ? '−' : '+') + minuteToText(Math.abs(offset));
}

async function settingsPage(version) {
  const [settings, diagnostics, device] = await Promise.all([
    api('/settings').catch(error => ({ error })), api('/diagnostics'), api('/status'),
  ]);
  const inputs = device.mode === 'simulation' ? await api('/simulation/sensors') : null;
  if (version !== pageVersion) return;
  const monitored = settings.error ? `<p class="description">${safe(explain(settings.error))}</p>` :
    `<section class="card"><h2>监测设置</h2>
      <div class="grid"><label>传感器采集间隔 (秒)<input name="sample" type="number" min="1" max="300" required value="${settings.sampleIntervalMs / 1000}"></label>
      <label>首页显示刷新间隔 (秒)<input name="refresh" type="number" min="1" max="60" required value="${settings.dashboardRefreshMs / 1000}"></label>
      <label>监测历史保存间隔 (秒)<input name="history" type="number" min="1" max="86400" required value="${settings.historySampleIntervalMs / 1000}"></label></div>
      <p class="description">采集控制测量频率，刷新控制页面读取频率，历史间隔控制定期留档。</p></section>
      <section class="card"><h2>时间设置</h2><dl>
        ${detail('当前固定时区', offsetText(settings.utcOffsetMinutes))}
        ${detail('时间来源', device.timeSource === 'windows' ? 'Windows 本地时钟' : '未报告')}
        ${detail('有效状态', device.utcSeconds == null ? '时间不可用' : '可读取时间')}
      </dl><label>固定时区偏移 (±HH:MM)
        <input name="offset" required placeholder="+08:00" value="${offsetText(settings.utcOffsetMinutes).slice(3).replace('−', '-')}"></label>
        <p class="description">调整时区时继续按已保存的额度日期和定时保护处理。</p></section>
      <section class="card"><h2>自动灌溉允许时段</h2>
        <label class="check"><input name="window" type="checkbox"${settings.autoWindowEnabled ? ' checked' : ''}>限制自动灌溉时段</label>
        <div class="grid section">
        <label>开始<input name="start" type="time" required value="${minuteToText(settings.autoStartMinute)}"></label>
        <label>结束（可填 24:00）<input name="end" required inputmode="numeric" placeholder="23:00" value="${minuteToText(settings.autoEndMinute)}"></label>
        </div><p class="description">时段影响定时及智能灌溉。手动灌溉和监测可全天使用。</p></section>
      <div class="actions"><button>保存系统设置</button></div><p class="feedback" role="status" hidden></p>`;
  const degraded = diagnostics.configurationStorage !== 'loaded' || diagnostics.runtimeStorage !== 'loaded' ||
    diagnostics.runtimeSaveFailed || diagnostics.irrigationHistoryWriteFailed || diagnostics.monitoringHistoryWriteFailed;
  page.innerHTML = heading(titles.settings, '调整监测、时区和自动灌溉时段。') +
    `<form class="grid settings-grid" id="system-form">${monitored}</form>
      <details class="card section device-diagnostics"><summary>设备诊断 · ${degraded ? '有项目需要检查' : '状态正常'}</summary>
      <dl>
      ${detail('服务状态', enumText(bootNames, device.bootStatus))}
      ${detail('配置存储', diagnostics.configurationStorage === 'loaded' ? '已加载' : '不可用')}
      ${detail('灌溉账本', diagnostics.runtimeStorage === 'loaded' ? '已加载' : '不可用')}
      ${detail('账本保存', diagnostics.runtimeSaveFailed ? '出现错误' : '无错误')}
      ${detail('灌溉历史写入', diagnostics.irrigationHistoryWriteFailed ? '出现错误' : '无错误')}
      ${detail('监测历史写入', diagnostics.monitoringHistoryWriteFailed ? '出现错误' : '无错误')}
      </dl></details>`;
  const system = $('#system-form');
  system.addEventListener('submit', event => {
    event.preventDefault();
    const data = new FormData(system);
    const offset = /^([+-])([01]\d|2[0-3]):([0-5]\d)$/.exec(data.get('offset'));
    const end = /^(?:[01]\d|2[0-3]):[0-5]\d$|^24:00$/.test(data.get('end'));
    if (!offset || !end) {
      feedback($('.feedback', system), '请检查时区偏移和结束时间的格式。', 'error');
      return;
    }
    const utcOffsetMinutes = (offset[1] === '-' ? -1 : 1) * timeToMinute(offset[2] + ':' + offset[3]);
    saveForm(system, '/settings', { sampleIntervalMs: Number(data.get('sample')) * 1000,
      dashboardRefreshMs: Number(data.get('refresh')) * 1000, historySampleIntervalMs: Number(data.get('history')) * 1000,
      utcOffsetMinutes, autoWindowEnabled: data.has('window'), autoStartMinute: timeToMinute(data.get('start')),
      autoEndMinute: timeToMinute(data.get('end')) }, '系统设置已保存。', () => {
      $('dd', system).textContent = offsetText(utcOffsetMinutes);
      void pollStatus();
    });
  });
  if (inputs) {
    addSimulatorForm(inputs);
    page.insertAdjacentHTML('beforeend', `<form class="card section" id="clock-form"><h2>模拟时间</h2>
      <p class="description">调整本次运行速度。时间与采样会一起推进，灌溉、额度和时段保护继续生效。</p>
      <label class="section">推进速度<select name="rate">${[1, 4, 10].map(rate =>
        `<option value="${rate}"${device.clockRate === rate ? ' selected' : ''}>${rate} 倍</option>`).join('')}</select></label>
      <div class="actions"><button>应用推进速度</button></div><p class="feedback" role="status" hidden></p></form>`);
    const clock = $('#clock-form');
    clock.addEventListener('submit', event => {
      event.preventDefault();
      saveForm(clock, '/simulation/clock', { rate: Number(clock.elements.rate.value) }, '推进速度已应用。');
    });
  }
}

function addSimulatorForm(input) {
  const statusMenu = (key, value) => `<select name="${key}">${Object.entries({
    success: '正常', missing: '缺测', failed: '失败', invalid: '无效读数',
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

async function saveForm(form, path, body, success, after) {
  const button = $('button', form);
  button.disabled = true;
  try {
    await api(path, 'PUT', body);
    feedback($('.feedback', form), success);
    after?.();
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
      const [configuredPlants, configuredZones, sensors, pumps, groups, capabilities, monitoring] = await Promise.all(
        ['/plants', '/zones', '/sensors', '/pumps', '/groups', '/capabilities', '/monitoring/latest'].map(path => api(path)));
      if (version !== pageVersion) return;
      plants = configuredPlants;
      zones = configuredZones;
      const data = { plants, zones, sensors, pumps, groups, capabilities, monitoring };
      if (route === 'plants') renderPlants(data, selected, version);
      else irrigationPage(selected, data);
    }
  } catch (error) {
    if (version === pageVersion) {
      page.innerHTML = heading(titles[route]) + '<div class="card"><p id="page-error"></p><div class="actions"><button id="reload-page">重试读取</button></div></div>';
      $('#page-error').textContent = explain(error);
      $('#reload-page').addEventListener('click', navigate);
    }
  }
}

function stopMessage(message, tone) {
  feedback($('#global-feedback'), message, tone);
  feedback($('.modal-stop-feedback'), message, tone);
}

async function stopAll() {
  if (stopPending || stopSubmitting) return;
  stopSubmitting = true;
  const button = $('#stop-all');
  button.disabled = true;
  $('.modal-stop').disabled = true;
  stopMessage('正在提交停止请求。');
  try {
    await api('/irrigation/stop', 'POST', {});
    stopPending = true;
    stopMessage('停止请求已提交，正在确认停止和自动暂停状态。');
    void pollStatus();
  } catch (error) {
    button.disabled = false;
    $('.modal-stop').disabled = false;
    stopMessage(error.status ? explain(error) : '连接中断，停止状态未知。请确认服务状态或重试停止。', 'error');
  } finally {
    stopSubmitting = false;
  }
}
$('#stop-all').addEventListener('click', stopAll);
$('.modal-stop').addEventListener('click', stopAll);
window.addEventListener('hashchange', () => { void navigate(); void pollStatus(); });
void navigate();
void pollStatus();
