import { api } from './api.js';
import { automaticStateText, minuteToText, nextPlanText, scheduleText, soilMoisture } from './presentation.js';
import { mountMonitoringHistory } from './history.js';
let renderManagement, refreshPlantReadings, refreshIrrigationCards, closeEditors, timeToMinute;
let confirmDefaults, restoreButton;

const $ = (selector, root = document) => root.querySelector(selector);
const page = $('#page');
const titles = { home: '阳台概览', plants: '植物管理', irrigation: '灌溉管理', history: '历史记录', settings: '系统设置' };
const phaseNames = {
  idle: '空闲', preparing: '正在保存本次灌溉', awaiting_start: '等待启动',
  running: '供水控制中', stopping: '正在确认停止', settling: '正在保存灌溉结果',
};
const resultNames = { completed: '已完成', stopped: '已停止', failed: '执行失败', unknown: '用水结果未知' };
const bootNames = {
  ready: '服务就绪', waiting_for_pumps: '等待泵控就绪', initializing: '正在初始化',
  pump_unavailable: '泵控初始化失败',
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
  connection_lost: '无法连接设备，请检查网络', invalid_response: '无法读取设备响应', busy: '正在处理本次灌溉，请稍后',
  single_limit: '目标水量超过该分区的单次限额', daily_limit: '目标水量超过该分区的当日剩余额度',
  duration: '目标水量换算出的时长超出水泵运行范围', invalid_request: '请求参数无效',
  fault_locked: '设备因故障暂停灌溉。请检查故障后解除锁定', critical_state: '设备正在准备，请稍后操作',
  save_failed: '灌溉数据保存异常。请在设备诊断中查看状态', not_ready: '该分区尚未满足灌溉条件',
  invalid_time: '设备时间尚未确认，暂无法核对今日额度', crosses_midnight: '本次灌溉会跨过午夜，请减少水量或稍后再试',
  capacity: '短时间内灌溉操作过多，请稍后再试。', request_conflict: '本次操作与之前的操作重复，请核对后重新发起',
  ticket_unavailable: '暂时无法发起操作，请稍后再试',
  restore_changed: '保存值已变化。请重新查看变化并确认。',
  restore_unconfirmed: '暂时无法确认恢复结果。请关闭窗口，重新读取设置和自动暂停状态。',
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
  soil_point_required: '请分别填写干点和湿点', soil_adc_integer: 'ADC 原始值须为整数',
  soil_adc_range: 'ADC 原始值超出当前设备的有效范围', soil_voltage_number: '请填写有效的电压数值',
  soil_voltage_range: '电压超出当前设备的有效换算范围',
  invalid_pump_flow: '请填写有效的标定水量与时长',
  invalid_pump_limits: '最长运行时长必须大于或等于最短运行时长，两者都须为正数',
  invalid_limits: '水泵运行时限有误，请检查水泵设置',
  invalid_flow: '水泵流量有误，请检查标定数据',
  invalid_schedule_minute: '请填写有效的定时时刻',
  invalid_schedule_repeat: '请填写有效的重复日期、星期或间隔天数',
  duplicate_schedule_minute: '同一分区的定时时刻不能重复',
  invalid_dose_or_limit: '已填写的剂量和额度须为正数',
  too_few_group_members: '分组至少需要两个不同的分区', duplicate_group_member: '请移除重复的分区',
  missing_pump_calibration: '请先绑定水泵通道并标定流量', missing_pump_limits: '请先设置水泵运行时限',
  missing_dose_limits: '请先设置分区的单次与每日上限', no_enabled_plants: '分区至少需要一盆已启用的植物',
  too_short: '水量太少，请增加本次灌水量', too_long: '本次水量对应的运行时间过长，请减少水量',
  invalid_moisture_threshold: '低湿度阈值须在 0 到 100% 之间', invalid_consecutive_count: '连续采样次数须为正整数',
  invalid_cooldown: '冷却时间须为正数', not_found: '该项目已被删除或当前不可用',
  output_disabled: '水泵控制暂不可用，请检查设备状态',
  invalid_credentials: '请检查 Wi-Fi 名称及密码',
  firmware_busy: '设备正在处理固件，或正在确认本次启动',
  firmware_irrigation_busy: '请等待灌溉执行并保存结算后再试',
  firmware_unavailable: '设备暂时无法升级，请检查系统设置中的设备状态',
  firmware_too_large: '固件超过 4 MiB 应用槽容量',
  firmware_binary_required: '请选择固件 BIN 文件',
  invalid_firmware_image: '所选文件无法通过校验，请选择适用于 PlantHub Rev B 的固件',
  invalid_content_length: '请求大小无效或接收不完整',
  firmware_timeout: '固件接收超时，请确认连接后重试',
  firmware_pause_failed: '自动暂停未能可靠保存，升级已中止',
  firmware_write_failed: '固件写入失败',
  firmware_boot_slot_failed: '固件已写入，但设备无法切换到新版本',
};
const sources = { manual: '手动', scheduled: '定时', smart: '智能', group: '分组' };
const stopReasons = { planned: '计划结束', manual: '人工停止', maximum_duration: '达到最长时限',
  clock_fault: '时钟异常', device_fault: '设备故障', interrupted: '执行中断', none: '未记录原因' };
const autoModes = { off: '关闭', scheduled: '定时', smart: '智能' };
const retryWindowMs = 290000;
const unknownRequest = '暂时无法确认本次是否已执行，请先核对历史和设备状态。';
let route = '';
let pageVersion = 0;
let status;
let irrigation;
let plants = [];
let zones = [];
let statusTimer;
let statusPolling = false;
let statusRevision = 0;
let statusFailures = 0;
let lastStatusAt = -Infinity;
let stateLive = false;
let stopPending = (() => {
  try { return sessionStorage.getItem('planthub-stop-pending') === '1'; }
  catch { return false; }
})();
let stopSubmitting = false;
let automaticAction = '';
let historyCursor = null;
let irrigationView = null;
let plantMonitor = null;
let homeRecent;
let homeAutomation = [];
let homeCheckedAt = -Infinity;
let recentNeedsRefresh = true;
const tracked = restoreRequests();
const feedbackTimeouts = new WeakMap();
const formRevisions = new WeakMap();

function restoreRequests() {
  try {
    const saved = JSON.parse(sessionStorage.getItem('planthub-requests') ?? '[]');
    return new Map(saved.filter(([, item]) => item?.body?.requestId &&
      (!item.finished || item.stage || item.unknown || (item.tone === 'warn' && !item.result)))
      .map(([zone, item]) => [zone, {
        body: item.body, sentAt: item.sentAt, stage: item.stage, result: item.result,
        // 重新加载时再次核实尚未由用户核对的缺失记录。
        finished: !!(item.finished && (item.stage === 'ended' || item.acknowledged)),
        acknowledged: item.acknowledged,
        unknown: item.unknown ?? (!item.stage || item.result === 'unknown'),
        retry: !item.finished && item.retry && withinWallRetryWindow(item),
      }]));
  } catch {
    return new Map();
  }
}

function withinWallRetryWindow(item) {
  const age = Date.now() - item.sentAt;
  return age >= 0 && age < retryWindowMs;
}

function mayRetry(item) { return withinWallRetryWindow(item); }

function rememberRequests() {
  try {
    sessionStorage.setItem('planthub-requests', JSON.stringify([...tracked]
      .filter(([, item]) => !item.finished || item.stage === 'ended' || item.unknown)
      .map(([key, item]) => [key, {
        body: item.body, sentAt: item.sentAt, stage: item.stage, result: item.result, finished: item.finished,
        unknown: item.unknown, retry: item.retry, acknowledged: item.acknowledged,
      }])));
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

function temporaryFeedback(element, message, tone = 'ok') {
  if (!element) return;
  clearTimeout(feedbackTimeouts.get(element));
  feedback(element, message, tone);
  if (!message) return;
  feedbackTimeouts.set(element, setTimeout(() => {
    if (element.textContent === message && element.dataset.tone === tone) feedback(element, '');
  }, tone === 'ok' ? 4000 : 10000));
}

function queueStatus() {
  statusRevision++;
  void pollStatus();
}

function connectionLost(message) {
  stateLive = false;
  homeAutomation = [];
  const connection = $('#connection');
  connection.textContent = '连接断开';
  connection.dataset.tone = 'error';
  feedback($('#state-age'), message ?? '连接中断。页面数据来自上次读取，暂无法确认当前状态。', 'warn');
  if ($('#home-execution')) $('#home-execution').innerHTML = '';
  updateHomeAutomation();
  if ($('#execution')) renderExecution();
  if (irrigationView) {
    irrigationView.live = false;
    refreshIrrigationCards(irrigationView);
  }
  for (const form of page.querySelectorAll('.irrigation-form')) {
    delete form.dataset.availability;
    form.dispatchEvent(new Event('availability'));
  }
}

function markStopPending(value) {
  stopPending = value;
  try { sessionStorage.setItem('planthub-stop-pending', value ? '1' : '0'); }
  catch { /* 当前页面继续跟踪停止状态。 */ }
}

function explain(error) {
  return errors[error.message] ?? `设备未能完成此操作。参考代码 ${error.message}`;
}

function autoText() {
  if (!irrigation || !status) return '—';
  if (irrigation.fault !== 'none') return '故障锁定，自动灌溉已暂停';
  if (irrigation.automaticPaused) return '全局自动已暂停';
  return status.automaticConfigured ? '已配置自动灌溉' : '各分区自动模式已关闭';
}

function executionPhase(current) {
  if (current.phase === 'idle') {
    if (current.runtimeSaveFailed) return '已空闲 · 运行状态保存失败';
    if (!current.stateReliable && status?.bootStatus === 'ready') return '已空闲 · 正在保存运行状态';
    if (current.group) return '分组处理中';
  }
  return current.phase === 'running' && current.pumpsVerifiedOff
    ? '已报告停泵，等待结算' : enumText(phaseNames, current.phase);
}

function updateHomeAutomation() {
  const summary = $('#home-auto-note');
  if (!summary) return;
  summary.textContent = '';
  if (!stateLive || !irrigation) return;
  const next = homeAutomation.reduce((nearest, zone) => {
    const plan = zone.autoRuntime?.nextPlan;
    return plan && (!nearest || plan.utcSeconds < nearest.autoRuntime.nextPlan.utcSeconds) ? zone : nearest;
  }, null);
  if (next) {
    const runtime = next.autoRuntime;
    const rule = next.rule.schedule.find(entry => entry.minuteOfDay === runtime.nextPlan.minuteOfDay);
    summary.textContent = `${next.name} · ${rule ? scheduleText(rule) + ' · ' : ''}下一计划 ${nextPlanText(runtime, !rule)}。以届时额度及设备状态为准。`;
    return;
  }
  const currentOnce = homeAutomation.find(zone =>
    Object.values(zone.autoRuntime?.onceStates ?? {}).some(state => state === 'active' || state === 'queued'));
  if (currentOnce) {
    summary.textContent = `${currentOnce.name} · ${automaticStateText(currentOnce.autoRuntime, irrigation)}`;
    return;
  }
  if (irrigation.automaticPaused || irrigation.fault !== 'none') return;
  const smart = homeAutomation.find(zone => zone.autoMode === 'smart');
  if (smart) summary.textContent = `${smart.name} · ${automaticStateText(smart.autoRuntime, irrigation)}`;
}

function updateStatusViews() {
  const connection = $('#connection');
  connection.textContent = status.mode === 'device' ? '局域网在线' : '本机在线';
  connection.dataset.tone = 'ok';
  $('#simulation-mark').hidden = status.mode !== 'simulation';
  $('#footer-mode').textContent = status.mode === 'simulation' ? 'Windows 模拟设备 · 无物理输出' :
    (status.stationIp ?? '设备地址不可用');
  $('#stop-all').disabled = stopSubmitting;
  for (const button of document.querySelectorAll('.modal-stop')) button.disabled = stopSubmitting;
  if ($('#summary')) {
    const device = status.bootStatus === 'ready' && (irrigation.phase !== 'idle' || !irrigation.stateReliable || irrigation.group)
      ? executionPhase(irrigation) : enumText(bootNames, status.bootStatus);
    $('#summary').innerHTML = `
      <div class="summary-group"><span class="muted">设备状态</span><strong>${device}</strong>
      ${irrigation.outputAvailable === false ? '<p class="description">泵输出不可用</p>' : ''}</div>
      <div class="summary-group"><span class="muted">自动灌溉</span><strong>${autoText()}</strong><p class="description" id="home-auto-note"></p></div>
      <div class="summary-group"><span class="muted">今日已用额度</span><strong>${display(status.todayUsedMl, ' mL')}</strong></div>
      ${irrigation.automaticPaused ? `<a class="button secondary" href="#irrigation">${irrigation.fault === 'none' ?
        '查看与恢复自动灌溉' : '查看故障'}</a>` : ''}
      <a class="button secondary" href="#history">查看记录</a>`;
    $('#home-execution').innerHTML = stateLive && irrigation.active ? executionDetails(irrigation.active, irrigation.group) : '';
    updateHomeAutomation();
  }
  if ($('#execution')) renderExecution();
}

async function pollStatus() {
  clearTimeout(statusTimer);
  if (statusPolling || document.hidden) return;
  statusPolling = true;
  const revision = statusRevision;
  const screen = pageVersion;
  try {
    if (stateLive && irrigation?.active && performance.now() - lastStatusAt > 3500)
      connectionLost('执行状态正在重新同步。');
    const device = await api('/status');
    if (revision !== statusRevision || screen !== pageVersion) return;
    const current = await api('/irrigation/status');
    if (revision !== statusRevision || screen !== pageVersion) return;
    const resuming = !stateLive || (status?.monotonicMs != null && device.monotonicMs < status.monotonicMs);
    const changed = irrigation?.phase !== current.phase || irrigation?.active?.executionId !== current.active?.executionId;
    const automaticChanged = irrigation?.automaticPaused !== current.automaticPaused || irrigation?.fault !== current.fault ||
      irrigation?.stateReliable !== current.stateReliable || irrigation?.outputAvailable !== current.outputAvailable ||
      (status?.utcSeconds == null) !== (device.utcSeconds == null);
    if (resuming || (changed && current.phase !== 'preparing') || device.todayUsedMl !== status?.todayUsedMl)
      recentNeedsRefresh = true;
    status = device;
    irrigation = current;
    if (automaticChanged || changed) homeAutomation = [];
    stateLive = true;
    lastStatusAt = performance.now();
    feedback($('#state-age'), '');
    if (resuming) {
      if ($('#reload-page')) void navigate();
      if (irrigationView) irrigationView.checkedAt = -Infinity;
      homeCheckedAt = -Infinity;
      for (const form of page.querySelectorAll('.irrigation-form')) delete form.dataset.availability;
    }
    const system = $('#system-form');
    if (system && (resuming || performance.now() - Number(system.dataset.syncedAt ?? 0) >= 15000)) {
      system.dataset.syncedAt = String(performance.now());
      system.dispatchEvent(new Event('settings-refresh'));
    }
    if (stopPending && !stopSubmitting && irrigation.automaticPaused && irrigation.pumpsVerifiedOff &&
        irrigation.phase === 'idle' && irrigation.stateReliable) {
      markStopPending(false);
      stopMessage(status.mode === 'device' ? '泵控已报告停止，自动灌溉已暂停。' : '灌溉已停止，自动灌溉已暂停。', 'ok', true);
    } else if (stopPending && irrigation.runtimeSaveFailed) {
      stopMessage('停止指令已提交，结算保存失败，服务将继续尝试保存。', 'error');
    } else if (stopPending && status.bootStatus !== 'ready') {
      stopMessage('已发出停止指令，当前无法确认停止状态。', 'warn');
    }
    updateStatusViews();
    if (automaticAction === 'resume' && !irrigation.automaticPaused ||
        automaticAction === 'unlock' && irrigation.fault === 'none') {
      temporaryFeedback($('#execution-feedback'), automaticAction === 'resume' ? '已恢复自动灌溉。' : '故障锁定已解除。');
      automaticAction = '';
    } else if (automaticAction && irrigation.runtimeSaveFailed) {
      feedback($('#execution-feedback'), '关键状态保存失败，等待服务重试。', 'error');
    }
    if (route === 'home' && $('#metrics') &&
        (performance.now() - homeCheckedAt >= status.dashboardRefreshMs || (changed && current.phase === 'idle'))) {
      homeCheckedAt = performance.now();
      await refreshMonitoring(screen, revision);
    } else if (route === 'plants' && plantMonitor) {
      await plantMonitor(revision);
    }
    if (revision !== statusRevision || screen !== pageVersion) return;
    if (route === 'irrigation') {
      if ($('#irrigation-tab .irrigation-form')) {
        if (irrigation.phase === 'idle' || changed || resuming) {
          const updated = await api('/zones');
          if (revision !== statusRevision || screen !== pageVersion) return;
          zones = updated;
        }
        updateQuota();
      }
      if (irrigationView) {
        const view = irrigationView;
        view.irrigation = irrigation;
        view.live = true;
        if (view.tab === 'zones' && (changed || automaticChanged || performance.now() - view.checkedAt >= 4000)) {
          view.checkedAt = performance.now();
          const [updatedZones, monitoring] = await Promise.all([api('/zones?view=automation'), api('/monitoring/latest')]);
          if (revision !== statusRevision || irrigationView !== view) return;
          if (recentNeedsRefresh && irrigation.phase === 'idle') {
            const recent = await api('/history/irrigation?latestPerZone=1').catch(() => null);
            if (revision !== statusRevision || irrigationView !== view) return;
            view.recent = recent;
            recentNeedsRefresh = false;
          }
          Object.assign(view, { zones: updatedZones, monitoring });
        }
        if (irrigationView === view && revision === statusRevision) refreshIrrigationCards(view);
      }
    }
    if (revision === statusRevision) await observeRequests();
    statusFailures = 0;
  } catch (error) {
    if (revision === statusRevision) {
      statusFailures++;
      connectionLost();
      if (stopPending) stopMessage('连接中断，暂时无法确认是否已停止。', 'warn');
    }
  } finally {
    statusPolling = false;
    const executionPage = route === 'irrigation' || route === 'home';
    const active = stopPending || (executionPage && irrigation?.phase && irrigation.phase !== 'idle');
    const delay = statusFailures ? Math.min(20000, 4000 * statusFailures) : active ? 800 :
      route === 'irrigation' ? 4000 : route === 'home' || route === 'plants' ? (status?.dashboardRefreshMs ?? 5000) : 5000;
    if (!document.hidden) statusTimer = setTimeout(pollStatus, revision !== statusRevision ? 0 : delay);
  }
}

function home() {
  page.innerHTML = heading(titles.home, '看看阳台的环境、植物和灌溉情况。', '<span id="air-sample" class="muted"></span>') +
    '<div id="metrics" class="grid metrics"></div><section class="section"><h2>我的植物</h2>' +
    '<div id="plant-readings" class="grid"></div></section><section class="section"><h2>灌溉概览</h2>' +
    '<div id="summary" class="card summary" aria-live="polite">正在读取设备状态…</div></section>' +
    '<div id="home-execution"></div>' +
    '<p id="monitor-feedback" class="feedback" hidden></p>';
  if (stateLive && status && irrigation) updateStatusViews();
}

async function refreshMonitoring(version, revision) {
  try {
    const [latest, configuredPlants, configuredZones, recent] = await Promise.all([
      api('/monitoring/latest'), api('/plants'), api('/zones?view=automation'),
      recentNeedsRefresh && (!homeRecent || irrigation.phase === 'idle')
        ? api('/history/irrigation?latestPerZone=1').catch(() => ({ records: null })) : homeRecent,
    ]);
    if (version !== pageVersion || revision !== statusRevision) return;
    if (recent !== homeRecent) {
      homeRecent = recent;
      recentNeedsRefresh = false;
    }
    plants = configuredPlants;
    zones = configuredZones;
    homeAutomation = zones;
    updateHomeAutomation();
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
      return `<article class="card business-card"><div class="card-title"><img alt="" src="/plant.svg">
        <div><h3>${safe(plant.name)}</h3><p class="description">${plant.enabled ? '已启用' : '已停用'} · ${plant.zoneId == null ? '未关联分区' : safe(zoneName(plant.zoneId))}</p></div>
        ${badge(readingStatus, valid ? 'ok' : 'warn')}</div>
        <div class="stat-row"><span class="muted">土壤相对湿度指数</span><strong class="reading">${valid || reading?.status === 'out_of_range' ? soilMoisture(moisture) : '—'}</strong></div>
        ${!valid || moisture == null ? '' : `<progress max="100" value="${moisture}" aria-label="土壤相对湿度指数"></progress>`}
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
    if (version === pageVersion && revision === statusRevision) feedback($('#monitor-feedback'), explain(error), 'error');
  }
}

const irrigationTabs = { manual: '手动灌溉', zones: '分区与规则', groups: '灌溉分组', pumps: '水泵管理' };

function managementActions() {
  const version = pageVersion;
  const current = () => version === pageVersion;
  return {
    explain,
    current,
    sync: () => queueStatus(),
    live: () => stateLive,
    reading: key => readingNames[key] ?? '未知状态',
    notify: (message, tone) => { if (current()) feedback($('#operation-feedback'), message, tone); },
    reload: async message => {
      if (!current()) return;
      await navigate();
      queueStatus();
      if (pageVersion === version + 1) temporaryFeedback($('#operation-feedback'), message);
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
  if (selected === 'probes') $('#probe-list').scrollIntoView({ block: 'start' });
  plantMonitor = async revision => {
    try {
      const snapshot = await api('/monitoring/latest');
      if (version === pageVersion && revision === statusRevision) refreshPlantReadings(data.plants, snapshot,
        key => readingNames[key] ?? '未知状态', data.capabilities);
    } catch {
      // 顶部连接状态统一反馈，保留上次可见资料。
    }
  };
}

function irrigationPage(selected, data) {
  const tab = Object.hasOwn(irrigationTabs, selected) ? selected : 'manual';
  irrigationView = tab === 'zones' || tab === 'pumps'
    ? { ...data, tab, live: stateLive, checkedAt: performance.now() } : null;
  const links = Object.entries(irrigationTabs).map(([id, label]) => `<a class="button secondary" href="#irrigation/${id}"
    ${id === tab ? 'aria-current="page"' : ''}>${label}</a>`).join('');
  page.innerHTML = heading(titles.irrigation, '设置供水方式，查看执行和保护状态。') +
    `<section id="execution" class="card" aria-label="执行状态"><div class="summary" id="execution-state" aria-live="polite"></div>
    <div class="actions"><button class="secondary" id="resume" hidden>恢复自动灌溉</button>
    <button class="secondary" id="unlock" hidden>解除故障锁定</button></div>
    <p class="feedback" id="execution-feedback" role="status" hidden></p>
    <p class="description" id="outputs-disabled" hidden>泵输出当前不可用，请查看设备状态。</p></section>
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
  updateQuota();
}

function quotaText(zone) {
  return '已用 ' + display(zone.usedMl, ' mL') + ' · 预留 ' + display(zone.reservedMl, ' mL') +
    ' · 可用 ' + display(zone.remainingMl, ' mL');
}

function manualCard(zone) {
  const linked = plants.filter(plant => plant.zoneId === zone.id).map(plant => plant.name);
  return `<form class="card business-card irrigation-form" data-key="${zone.id}" data-zone="${zone.id}">
    <div class="card-title"><div><h3>${safe(zone.name)}</h3><p class="description">${safe(linked.join('、') || '暂无关联植物')}
    · ${zone.pumpChannel == null ? '未绑定水泵通道' : '水泵通道 ' + zone.pumpChannel}</p></div>
    ${badge('自动' + enumText(autoModes, zone.autoMode))}</div>
    ${linked.length > 1 ? '<p class="description">本次灌溉将供水给整个分区。</p>' : ''}
    <p class="description">单次上限 ${display(zone.singleLimitMl, ' mL')} · 每日上限 ${display(zone.dailyLimitMl, ' mL')}</p>
    <p class="zone-details quota">${quotaText(zone)}</p>
    <label class="section">目标水量 (mL)<input name="dose" type="number" min="1" max="4294967295" step="1" required></label>
    <div class="dose-options">${quickDoseButtons(zone.quickDosesMl)}</div>
    <p class="description dose-blocked" hidden></p>
    ${executionFields('开始手动灌溉')}</form>`;
}

function quickDoseButtons(choices = []) {
  return choices.map(dose => `<button type="button" class="secondary quick-dose" data-dose="${dose}">${dose} mL</button>`).join('');
}

function groupCard(group) {
  return `<form class="card business-card irrigation-form" id="group-run-${group.id}" data-key="group:${group.id}" data-group="${group.id}">
    <h3>${safe(group.name)}</h3><p class="description">按成员顺序依次运行。请填写各分区的目标水量。</p>
    <div class="grid section">${group.zoneIds.map((id, index) => `<div data-dose-zone="${id}">
      <label>${index + 1}. ${safe(zoneName(id))} (mL)
      <input name="dose" type="number" min="1" max="4294967295" step="1" required></label>
      <div class="dose-options"></div><p class="description dose-blocked" hidden></p></div>`).join('')}</div>
    ${executionFields('开始分组灌溉')}</form>`;
}

function executionFields(label) {
  return `<p class="description estimate" role="status"></p><div class="actions"><button type="submit" disabled>${label}</button>
    <button type="button" class="secondary retry" hidden>查询原操作结果</button>
    <button type="button" class="secondary acknowledge" hidden>已核对设备和历史</button></div>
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
  const estimate = (message, error = '') => {
    output.textContent = message;
    output.dataset.error = error;
    renderDoseFeedback(form, tracked.get(key));
  };
  const sameInput = intent => JSON.stringify(intent) === JSON.stringify(request());
  let timer, version = 0, issuing = false;
  const preview = () => {
    clearTimeout(timer);
    const mine = ++version;
    form.dataset.previewReady = '';
    estimate('');
    renderRequest(key);
    if (!stateLive || document.hidden) {
      estimate('同步设备状态后可预览。');
      return;
    }
    if (!doseInputs.every(input => input.value && input.validity.valid)) return;
    const statusAtPreview = statusRevision;
    timer = setTimeout(async () => {
      if (document.hidden || !form.isConnected || statusAtPreview !== statusRevision) return;
      const intent = request();
      const current = () => mine === version && statusAtPreview === statusRevision && stateLive && sameInput(intent) && form.isConnected;
      try {
        const result = await api('/irrigation/preview', 'POST', intent);
        if (current()) {
          estimate('计划 ' + result.targetVolumeMl + ' mL · 预计运行 ' +
            Number((result.plannedDurationMs / 1000).toFixed(3)) + ' 秒');
          form.dataset.previewReady = 'true';
          renderRequest(key);
        }
      } catch (error) { if (current()) estimate(explain(error), error.message); }
    }, 160);
  };
  form.addEventListener('input', preview);
  form.addEventListener('availability', preview);
  form.addEventListener('click', event => {
    const button = event.target.closest('.quick-dose');
    if (!button) return;
    const field = button.closest('[data-dose-zone]');
    (field ? $('[name="dose"]', field) : doseInputs[0]).value = button.dataset.dose;
    preview();
  });
  form.addEventListener('submit', async event => {
    event.preventDefault();
    const pending = tracked.get(key);
    if (!stateLive || issuing || form.dataset.previewReady !== 'true' || blockNewRequest(pending)) return;
    issuing = true;
    const intent = request();
    form.dataset.issuing = 'true';
    renderRequest(key);
    try {
      await api('/irrigation/preview', 'POST', intent);
      if (!stateLive || !form.isConnected || !sameInput(intent)) return;
      const { requestId } = await api('/irrigation/tickets', 'POST', {});
      if (!stateLive || !form.isConnected || !sameInput(intent)) return;
      const next = { body: { requestId, ...intent }, sentAt: Date.now(), unknown: true };
      tracked.set(key, next);
      await sendRequest(key, next);
    } catch (error) {
      feedback($('.request-feedback', form), explain(error), 'error');
    } finally {
      issuing = false;
      form.dataset.issuing = '';
      preview();
    }
  });
  $('.retry', form).addEventListener('click', async () => {
    const item = tracked.get(key);
    if (!stateLive || !item?.retry || item.checking || item.sending) return;
    if (mayRetry(item)) await sendRequest(key, item, true);
  });
  $('.acknowledge', form).addEventListener('click', () => {
    const item = tracked.get(key);
    if (!stateLive || !item?.unknown || !item.finished) return;
    item.acknowledged = true;
    rememberRequests();
    renderRequest(key);
  });
  if (Number(selected) === key) doseInputs[0].focus();
  renderRequest(key);
  preview();
}

function updateQuota() {
  if (!$('#irrigation-tab')) return;
  for (const row of page.querySelectorAll('form[data-zone], [data-dose-zone]')) {
    const zone = zones.find(entry => entry.id === Number(row.dataset.zone ?? row.dataset.doseZone));
    if (!zone) continue;
    if ($('.quota', row)) $('.quota', row).textContent = quotaText(zone);
    const blocked = $('.dose-blocked', row);
    blocked.dataset.reason = zone.quickDoseBlocked ?? '';
    feedback(blocked, zone.quickDoseBlocked ? explain({ message: zone.quickDoseBlocked }) : '', 'warn');
    const choices = JSON.stringify(zone.quickDosesMl ?? []);
    if (row.dataset.choices !== choices) {
      row.dataset.choices = choices;
      $('.dose-options', row).innerHTML = quickDoseButtons(zone.quickDosesMl);
      const form = row.closest('.irrigation-form');
      renderRequest(form.dataset.group ? form.dataset.key : Number(form.dataset.key));
    }
  }
  const availability = JSON.stringify([stateLive, zones, irrigation?.phase, irrigation?.fault,
      irrigation?.stateReliable, irrigation?.outputAvailable]);
  for (const form of page.querySelectorAll('.irrigation-form')) {
    const key = form.dataset.group ? form.dataset.key : Number(form.dataset.key);
    renderDoseFeedback(form, tracked.get(key));
    if (form.dataset.availability !== availability) {
      form.dataset.availability = availability;
      form.dispatchEvent(new Event('availability'));
    }
  }
}

async function action(path, message) {
  const output = $('#execution-feedback');
  const version = pageVersion;
  try {
    await api('/irrigation/' + path, 'POST', {});
    if (version === pageVersion) {
      automaticAction = path;
      feedback(output, message);
    }
    queueStatus();
  } catch (error) {
    if (!error.status || error.message === 'save_failed') feedback(output, explain(error), 'error');
    else temporaryFeedback(output, explain(error), 'error');
    queueStatus();
  }
}

function executionDetails(active, group) {
  if (!active) return '';
  const seconds = ms => ms == null ? '—' : display(Number((ms / 1000).toFixed(3)), ' 秒');
  return `<div class="run-details"><p class="description">
    ${safe(active.zoneName ?? zoneName(active.zoneId))} · ${enumText(sources, active.source)}
    · 目标 ${active.targetVolumeMl} mL · 执行编号 ${safe(active.executionId)}</p>
    <p class="description">${safe(active.pumpName ?? '水泵')} · 通道 ${display(active.channel)}
    · 计划 ${seconds(active.plannedDurationMs)} · 确认后运行 ${seconds(active.elapsedMs)}
    · 估算水量 ${active.estimatedVolumeMl == null ? '—' : display(Number(active.estimatedVolumeMl.toFixed(2)), ' mL')}</p>
    ${active.plannedProgressMs == null ? '' : `<progress aria-label="计划时间进度"
      max="${active.plannedDurationMs}" value="${active.plannedProgressMs}"></progress>`}
    <p class="description">计划剩余 ${seconds(active.remainingMs)}
    ${active.remainingMs === 0 ? ' · 等待设备确认停止' : ''}</p>
    ${group ? `<p class="description" id="group-progress">${safe(group.name ?? '灌溉分组')}
    · 第 ${group.memberIndex + 1} / ${group.memberCount} 个分区
    · 已确认完成 ${group.completedCount} 个${group.completedCount ?
      '（' + safe(group.zoneIds.slice(0, group.completedCount).map(zoneName).join('、')) + '）' : ''}
    ${group.ending ? ' · ' + (group.ending === 'completed' ? '已确认停泵' : enumText(resultNames, group.ending)) + '，等待可靠结算' +
        (group.memberIndex + 1 < group.memberCount ? '，已取消后续分区' : '') :
      ' · 后续计划 ' + safe(group.zoneIds.slice(group.memberIndex + 1).map((id, index) =>
        zoneName(id) + ' ' + group.orderedDosesMl[group.memberIndex + index + 1] + ' mL').join('、') || '无')}</p>` : ''}
    </div>`;
}

function renderExecution() {
  const holder = $('#execution-state');
  if (!holder || !irrigation) return;
  $('#outputs-disabled').hidden = irrigation.outputAvailable !== false;
  const { phase, active, fault, automaticPaused, pumpsVerifiedOff, stateReliable, runtimeSaveFailed, group } = irrigation;
  holder.innerHTML = `<div class="summary-group"><span class="muted">执行状态</span>
    <strong>${stateLive ? executionPhase(irrigation) : '当前状态未知'}</strong>
    ${stateLive ? executionDetails(active, group) : ''}</div>
    <div class="summary-group"><span class="muted">自动与故障</span><strong>${autoText()}</strong>
    <p class="description">${enumText(faultNames, fault)}${runtimeSaveFailed ? ' · 关键状态保存失败' : ''}</p></div>`;
  const canAct = stateLive && phase === 'idle' && pumpsVerifiedOff && stateReliable && status?.bootStatus === 'ready';
  $('#resume').hidden = !automaticPaused || fault !== 'none';
  $('#resume').disabled = !canAct;
  $('#unlock').hidden = fault === 'none';
  $('#unlock').disabled = !canAct;
}

function renderRequest(zone) {
  const form = $(`.irrigation-form[data-key="${CSS.escape(String(zone))}"]`);
  if (!form) return;
  const item = tracked.get(zone);
  const pending = blockNewRequest(item) || form.dataset.issuing === 'true';
  form.querySelectorAll('[name="dose"], .quick-dose').forEach(input => { input.disabled = pending; });
  $('button[type="submit"]', form).disabled = !stateLive || pending || form.dataset.previewReady !== 'true';
  $('.retry', form).hidden = !stateLive || !item?.retry || item.sending || !mayRetry(item);
  $('.acknowledge', form).hidden = !item?.unknown || !item.finished || item.acknowledged;
  $('.acknowledge', form).disabled = !stateLive;
  let message = '';
  let tone = 'neutral';
  if (item?.sending) message = '正在提交本次操作…';
  else if (item?.unknown && !item.acknowledged) {
    message = item.stage === 'accepted' || item.stage === 'in_progress'
      ? '设备已受理原操作，暂无法确认最终结果。请先核对历史和设备状态。' : unknownRequest;
    tone = 'warn';
  }
  else if (item?.unknown) message = '上次操作结果未确认，已由你核对。';
  else if (item?.stage === 'ended') {
    message = '上次灌溉结果 · ' + (resultNames[item.result] ?? '结果未知');
    if (item.body.groupId && item.result !== 'completed') message += '。剩余分区已取消，请查看灌溉记录。';
  } else if (item?.stage === 'accepted') message = '设备已收到本次操作，等待执行。';
  else if (item?.stage === 'in_progress') message = '正在处理本次灌溉，请稍后。';
  else if (item?.rejection && (Date.now() < item.feedbackUntil ||
           (item.rejection === 'save_failed' && irrigation?.runtimeSaveFailed))) {
    message = '上次操作未执行 · ' + explain({ message: item.rejection });
  }
  if (item?.unknown && !item.acknowledged && item.body.requestId) {
    message += ' 原请求编号 ' + item.body.requestId +
      (item.body.groupId == null ? '。' : '，分组编号 ' + item.body.groupId + '。');
  }
  feedback($('.request-feedback', form), message, tone);
  renderDoseFeedback(form, item);
}

function renderDoseFeedback(form, item) {
  const estimate = $('.estimate', form);
  const requestShown = blockNewRequest(item) && !$('.request-feedback', form).hidden;
  const previewBusy = estimate.dataset.error === 'busy';
  estimate.hidden = previewBusy && requestShown;
  let busyShown = requestShown || previewBusy;
  for (const blocked of form.querySelectorAll('.dose-blocked[data-reason="busy"]')) {
    blocked.hidden = busyShown;
    busyShown = true;
  }
}

function blockNewRequest(item) {
  return !!item && (!item.finished || (item.unknown && !item.acknowledged));
}

function applyReceipt(item, receipt) {
  if (receipt?.requestId !== item.body.requestId ||
      !['accepted', 'in_progress', 'ended'].includes(receipt.stage) ||
      (receipt.stage === 'ended' && !Object.hasOwn(resultNames, receipt.result))) return false;
  if (item.stage === 'ended' || (item.stage === 'in_progress' && receipt.stage === 'accepted')) return true;
  item.stage = receipt.stage;
  item.result = receipt.result;
  item.retry = false;
  item.finished = receipt.stage === 'ended';
  item.unknown = item.finished && receipt.result === 'unknown';
  item.rejection = null;
  return true;
}

async function sendRequest(zone, item, retryOnly = false) {
  item.sending = true;
  rememberRequests();
  renderRequest(zone);
  try {
    const receipt = await api('/irrigation/requests', retryOnly ? 'PUT' : 'POST', item.body);
    if (!applyReceipt(item, receipt) && !item.finished) {
      item.unknown = true;
      item.retry = true;
    }
  } catch (error) {
    if (!retryOnly && !item.stage && error.requestRejected) {
      item.retry = false;
      item.finished = true;
      item.unknown = false;
      item.rejection = error.message;
      item.feedbackUntil = Date.now() + 10000;
    } else if (!item.finished) {
      item.unknown = true;
      item.retry = true;
    }
  } finally {
    item.sending = false;
    rememberRequests();
    renderRequest(zone);
    queueStatus();
  }
}

async function observeRequests() {
  if (document.hidden) return;
  const now = Date.now();
  const pending = [...tracked].filter(([, item]) => !item.finished && !item.sending && !item.checking &&
    now - (item.lastChecked ?? 0) >= 1600).sort(([, a], [, b]) => (a.lastChecked ?? 0) - (b.lastChecked ?? 0));
  await Promise.all(pending.slice(0, 2).map(async ([zone, item]) => {
    item.checking = true;
    item.lastChecked = Date.now();
    try {
      const receipt = await api('/irrigation/requests?requestId=' + encodeURIComponent(item.body.requestId));
      if (tracked.get(zone) === item && !item.sending && !applyReceipt(item, receipt)) item.unknown = true;
    } catch (error) {
      if (tracked.get(zone) !== item || item.sending) return;
      item.unknown = true;
      if (error.status === 404 && error.message === 'request_not_found') {
        item.finished = Date.now() - item.sentAt >= retryWindowMs;
        item.retry = !item.finished;
      }
    } finally {
      item.checking = false;
      rememberRequests();
      renderRequest(zone);
    }
  }));
}

async function historyPage(version, older = false) {
  if (!$('#irrigation-history')) {
    page.innerHTML = heading(titles.history) + '<div id="monitoring-history"></div>' +
      '<section class="section"><h2>灌溉记录</h2><div id="irrigation-history"></div></section>';
    mountMonitoringHistory($('#monitoring-history'), () => version === pageVersion, () => status?.utcOffsetMinutes ?? 0);
  }
  const list = $('#irrigation-history');
  const load = older => historyPage(version, older);
  let data, device;
  try {
    [data, device] = await Promise.all([
      api('/history/irrigation' + (older ? '?beforeExecutionId=' + historyCursor : '')),
      status ?? api('/status'),
    ]);
  } catch (error) {
    if (version !== pageVersion) return;
    if (!$('#history-feedback', list)) list.innerHTML = '<p id="history-feedback" class="feedback" role="status" hidden></p>' +
      '<button type="button" class="secondary">重新读取灌溉记录</button>';
    feedback($('#history-feedback', list), explain(error), 'error');
    $('button', list).onclick = () => load(false);
    return;
  }
  if (version !== pageVersion) return;
  status ??= device;
  historyCursor = data.nextBeforeExecutionId;
  const rows = data.records.map(row => `<tr><td>${row.startedAtUtcSeconds == null ? '未记录' : stamp(row.startedAtUtcSeconds)}</td>
    <td>${safe(zoneName(row.zoneId))}</td><td>${enumText(sources, row.source)}</td><td>${row.targetVolumeMl} mL</td>
    <td>${enumText(resultNames, row.result)} · ${enumText(stopReasons, row.stopReason)}</td>
    <td>${row.actualDurationMs == null ? '未知' : row.actualDurationMs / 1000 + ' 秒'}</td>
    <td>${row.estimatedVolumeMl == null ? '未知' : Number(row.estimatedVolumeMl.toFixed(2)) + ' mL'}</td></tr>`).join('');
  list.innerHTML = `<div class="card table-wrap">${rows ? `<table><thead><tr><th>开始时间</th><th>分区</th><th>灌溉方式</th>
    <th>目标水量</th><th>结果与结束原因</th><th>确认运行时长</th><th>估算水量</th></tr></thead><tbody>${rows}</tbody></table>` :
    '<p class="muted">暂无灌溉记录。执行并结算一次灌溉后，记录会出现在这里。</p>'}</div>
    <div class="actions"><button type="button" id="latest-history" class="secondary">刷新最新记录</button>
      ${historyCursor ? '<button type="button" class="secondary" id="older-history">较早记录</button>' : ''}</div>
    ${data.limited ? '<p class="description section">当前仅显示设备保留的近期查询范围。</p>' : ''}
    <p id="history-feedback" class="feedback" role="status" hidden></p>`;
  $('#latest-history').onclick = () => load(false);
  const olderButton = $('#older-history');
  if (olderButton) olderButton.onclick = () => load(true);
}

function offsetText(offset) {
  return 'UTC' + (offset < 0 ? '−' : '+') + minuteToText(Math.abs(offset));
}

async function settingsPage(version) {
  const [settings, device, defaults] = await Promise.all([
    api('/settings').catch(error => ({ error })), status ?? api('/status'), api('/settings/defaults'),
  ]);
  if (version !== pageVersion) return;
  const monitored = settings.error ? `<p class="description">${safe(explain(settings.error))}</p>` :
    `<section class="card"><h2>监测设置</h2>
      <div class="grid"><label>传感器采集间隔 (秒)<input name="sample" type="number" min="1" max="300" required value="${settings.sampleIntervalMs / 1000}"></label>
      <label>首页显示刷新间隔 (秒)<input name="refresh" type="number" min="1" max="60" required value="${settings.dashboardRefreshMs / 1000}"></label>
      <label>监测历史保存间隔 (秒)<input name="history" type="number" min="1" max="86400" required value="${settings.historySampleIntervalMs / 1000}"></label></div>
      <p class="description">采集控制测量频率，刷新控制页面读取频率，历史间隔控制定期留档。</p></section>
      <section class="card"><h2>时间设置</h2><dl>
        ${detail('当前固定时区', offsetText(settings.utcOffsetMinutes))}
        ${detail('时间来源', device.timeSource === 'windows' ? 'Windows 本地时钟' :
          device.timeSource === 'sntp' ? 'SNTP 校准时间' : '尚无可信时间')}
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
  page.innerHTML = heading(titles.settings, '调整监测、时区和自动灌溉时段。') +
    `<form class="grid settings-grid" id="system-form">${monitored}</form>
      <details class="card section device-diagnostics"><summary>设备诊断</summary><div></div></details>`;
  const diagnosticPanel = $('.device-diagnostics');
  diagnosticPanel.addEventListener('toggle', async () => {
    if (!diagnosticPanel.open || document.hidden || diagnosticPanel.dataset.loading) return;
    const content = $('div', diagnosticPanel);
    content.textContent = '正在读取设备诊断…';
    diagnosticPanel.dataset.loading = 'true';
    try {
      const diagnostics = await api('/diagnostics');
      if (version !== pageVersion || !diagnosticPanel.open) return;
      content.innerHTML = `<dl>${detail('服务状态', enumText(bootNames, (status ?? device).bootStatus))}
        ${detail('配置存储', diagnostics.configurationStorage === 'loaded' ? '已加载' : '不可用')}
        ${detail('灌溉账本', diagnostics.runtimeStorage === 'loaded' ? '已加载' : '不可用')}
        ${detail('账本保存', diagnostics.runtimeSaveFailed ? '出现错误' : '无错误')}
        ${diagnostics.historyMounted == null ? '' : detail('历史存储', diagnostics.historyMounted ? '已挂载' : '不可用')}
        ${detail('灌溉历史写入', diagnostics.irrigationHistoryWriteFailed ? '出现错误' : '无错误')}
        ${detail('监测历史写入', diagnostics.monitoringHistoryWriteFailed ? '出现错误' : '无错误')}
        ${diagnostics.irrigationTrace ? [
          detail('灌溉阶段', enumText(phaseNames, diagnostics.irrigationTrace.phase)),
          detail('当前请求编号', diagnostics.irrigationTrace.requestId ?? '—'),
          detail('当前分组编号', diagnostics.irrigationTrace.groupId ?? '—'),
          detail('当前执行编号', diagnostics.irrigationTrace.executionId ?? '—'),
          detail('最近分配的执行编号', diagnostics.irrigationTrace.lastExecutionId),
        ].join('') : ''}</dl>`;
    } catch (error) {
      content.textContent = explain(error);
    } finally {
      delete diagnosticPanel.dataset.loading;
    }
  });
  const system = $('#system-form');
  if (!settings.error) wireSettingsDefaults(system, settings, defaults.settings, version);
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
      system.dispatchEvent(new Event('settings-saved'));
      queueStatus();
    });
  });
  if (device.mode === 'simulation') {
    const { renderSimulation } = await import('./simulation.js');
    await renderSimulation(page, device, saveForm, () => version === pageVersion);
  } else {
    renderDeviceNetwork(device);
    await renderFirmwareCard(version);
  }
}

function uploadFirmware(file, report) {
  return new Promise((resolve, reject) => {
    const request = new XMLHttpRequest();
    request.open('POST', '/api/v1/firmware');
    request.timeout = 185000;
    request.responseType = 'json';
    request.setRequestHeader('Content-Type', 'application/octet-stream');
    request.upload.addEventListener('progress', event => report(event.loaded));
    request.addEventListener('load', () => {
      const result = request.response;
      if (request.status === 202 && result?.build && result?.slot && result?.version) resolve(result);
      else reject(new Error(result?.error?.code ?? 'connection_lost'));
    });
    for (const event of ['error', 'timeout', 'abort']) {
      request.addEventListener(event, () => reject(new Error('connection_lost')));
    }
    request.send(file);
  });
}

async function renderFirmwareCard(pageId) {
  const current = await api('/firmware').catch(() => null);
  if (pageId !== pageVersion || !current) return;
  page.insertAdjacentHTML('beforeend', `<section class="card section"><h2>固件升级</h2>
    <dl>${detail('当前软件版本', safe(current.version))}${detail('运行分区', safe(current.slot ?? '—'))}
    </dl><details class="device-diagnostics"><summary>技术详情</summary><dl>${detail('固件指纹', safe(current.build ?? '—'))}</dl></details>
    <p class="description section">升级会暂停自动灌溉。升级后请检查设备，再到灌溉管理恢复自动灌溉。</p>
    <form id="firmware-form"><label>选择固件文件<input type="file" name="image" accept=".bin" required></label>
    <div class="actions"><button>确认升级</button></div>
    <progress aria-label="固件上传进度" max="100" value="0" hidden></progress>
    <p class="feedback" role="status" hidden></p></form></section>`);
  const form = $('#firmware-form');
  const button = $('button', form);
  const progress = $('progress', form);
  const message = $('.feedback', form);
  if (current.state !== 'idle') {
    button.disabled = true;
    const states = { boot_failed: '设备未能通过启动检查，请检查设备。', checking: '设备正在检查新版本能否正常运行。',
      restarting: '设备即将重启，请稍后重新连接。', uploading: '设备正在接收和校验固件。' };
    feedback(message, states[current.state] ?? '设备正在处理升级，请稍后刷新设置页面。', 'warn');
  }
  form.addEventListener('submit', async event => {
    event.preventDefault();
    const file = form.elements.image.files[0];
    if (!file || file.size === 0 || file.size > 4 * 1024 * 1024) {
      feedback(message, '请选择不超过 4 MiB 的应用固件 BIN 文件。', 'error');
      return;
    }
    if (!window.confirm(`确认升级到所选固件 ${file.name}？设备将暂停自动灌溉并在校验通过后重启。`)) return;
    button.disabled = form.elements.image.disabled = true;
    progress.hidden = false;
    progress.value = 0;
    feedback(message, '正在上传固件…');
    try {
      const expected = await uploadFirmware(file, bytes => {
        progress.value = Math.floor(bytes * 100 / file.size);
        feedback(message, bytes >= file.size ? '上传完成，正在等待设备完成写入和校验…' : '正在上传固件…');
      });
      feedback(message, '固件已写入，正在等待设备重启并确认新版本…');
      const until = Date.now() + 70000;
      while (Date.now() < until && pageId === pageVersion) {
        await new Promise(resolve => setTimeout(resolve, 1500));
        const running = await api('/firmware').catch(() => null);
        if (running?.confirmed && running.build === expected.build &&
            running.slot === expected.slot && running.version === expected.version) {
          const details = form.closest('section').querySelectorAll('dd');
          [running.version, running.slot, running.build].forEach((value, i) => {
            details[i].textContent = value;
          });
          feedback(message, `已确认 ${running.version} 上线。请检查设备后主动恢复自动灌溉。`);
          queueStatus();
          return;
        }
      }
      feedback(message, '未能确认新版上线。请重新连接并核对当前版本与运行分区。', 'error');
    } catch (error) {
      feedback(message, error.message === 'connection_lost' ?
        '连接中断，暂时无法确认升级结果。请重新连接并核对当前版本。' :
        errors[error.message] ?? '升级失败，请核对设备状态。', 'error');
    } finally {
      button.disabled = form.elements.image.disabled = false;
    }
  });
}

function wireSettingsDefaults(form, original, defaults, version) {
  let saved = original;
  let reads = 0;
  const minutes = v => minuteToText(v);
  const fields = {
    sampleIntervalMs: ['sample', v => v / 1000],
    dashboardRefreshMs: ['refresh', v => v / 1000],
    historySampleIntervalMs: ['history', v => v / 1000],
    utcOffsetMinutes: ['offset', v => offsetText(v).slice(3).replace('−', '-')],
    autoWindowEnabled: ['window', v => v],
    autoStartMinute: ['start', minutes],
    autoEndMinute: ['end', minutes],
  };
  const categories = {
    monitoring: ['sampleIntervalMs', 'dashboardRefreshMs', 'historySampleIntervalMs'],
    time: ['utcOffsetMinutes'],
    autoWindow: ['autoWindowEnabled', 'autoStartMinute', 'autoEndMinute'],
  };
  for (const [field, [name]] of Object.entries(fields)) {
    const label = form.elements[name].closest('label');
    const holder = document.createElement('div');
    label.before(holder);
    holder.append(label);
    holder.insertAdjacentHTML('beforeend', restoreButton(field, saved[field], defaults[field]));
  }
  for (const [category, keys] of Object.entries(categories)) {
    const parent = form.elements[fields[keys[0]][0]].closest('section');
    parent.insertAdjacentHTML('beforeend', restoreButton(category, keys.every(key => saved[key] === defaults[key]), true));
  }
  const output = $('.feedback', form);
  const refresh = async (selected, changed, current = () => true) => {
    const reading = ++reads;
    const latest = await api('/settings');
    if (reading !== reads || version !== pageVersion) return;
    for (const [key, [name, format]] of Object.entries(fields)) {
      const input = form.elements[name];
      const checkbox = input.type === 'checkbox';
      const prior = checkbox ? input.checked : input.value;
      const normalize = value => checkbox ? value : String(value);
      if ((current() && selected.has(key)) || prior === normalize(format(saved[key]))) {
        if (checkbox) input.checked = format(latest[key]);
        else input.value = format(latest[key]);
      }
    }
    saved = latest;
    $('dd', form).textContent = offsetText(latest.utcOffsetMinutes);
    for (const button of form.querySelectorAll('[data-restore]')) {
      const target = button.dataset.restore;
      button.disabled = (categories[target] ?? [target]).every(key => saved[key] === defaults[key]);
    }
    if (changed && current()) temporaryFeedback(output, '已恢复所选系统默认值。');
  };
  form.addEventListener('click', async event => {
    const button = event.target.closest('[data-restore]');
    if (!button || !button.isConnected) return;
    const target = button.dataset.restore;
    const current = formContext(form);
    try {
      await confirmDefaults({ ...managementActions(), current }, { target }, (preview, changed) =>
        refresh(new Set(preview.changes.map(change => change.field)), changed, current));
    } catch (error) {
      if (current()) feedback(output, explain(error), 'error');
    }
  });
  const sync = () => { void refresh(new Set(), false).catch(() => {}); };
  form.addEventListener('settings-saved', sync);
  form.addEventListener('settings-refresh', sync);
}

function renderDeviceNetwork(device) {
  const states = { online: '已连接', connecting: '正在连接', waiting: '等待连接', setup_required: '待配网' };
  page.insertAdjacentHTML('beforeend', `<form class="card section" id="station-form"><h2>家庭 Wi-Fi</h2>
    <dl>${detail('连接状态', enumText(states, device.networkState))}
    ${detail('设备地址', device.stationIp == null ? '未获址' : safe(device.stationIp))}</dl>
    <p class="description">保存后设备会尝试切换网络。请从串口确认结果与新地址。</p>
    <label class="section">Wi-Fi 名称<input name="ssid" required maxlength="32" autocomplete="off"></label>
    <label class="section">Wi-Fi 密码<input name="password" type="password" maxlength="64" autocomplete="new-password"></label>
    <div class="actions"><button>提交网络配置</button></div><p class="feedback" role="status" hidden></p></form>`);
  const form = $('#station-form');
  form.addEventListener('submit', event => {
    event.preventDefault();
    const values = Object.fromEntries(new FormData(form));
    saveForm(form, '/network/station', values, '请求已受理。请从串口确认保存结果及设备地址。', () => form.reset());
  });
}

async function saveForm(form, path, body, success, after) {
  if (!stateLive) {
    feedback($('.feedback', form), '设备状态尚未同步，请恢复连接后再试。', 'warn');
    return;
  }
  const button = $('button[type="submit"], button:not([type])', form);
  button.disabled = true;
  const current = formContext(form);
  try {
    await api(path, 'PUT', body);
    if (current()) temporaryFeedback($('.feedback', form), success);
    if (form.isConnected) await after?.();
  } catch (error) {
    if (!current()) return;
    if (!error.status || error.message === 'save_failed' || error.status === 422) {
      feedback($('.feedback', form), explain(error), 'error');
    } else temporaryFeedback($('.feedback', form), explain(error), 'error');
  } finally {
    button.disabled = false;
    queueStatus();
  }
}

function formContext(form) {
  const revision = formRevisions.get(form);
  return () => form.isConnected && revision === formRevisions.get(form);
}

function clearSettingsFeedback(event) {
  if (route !== 'settings') return;
  const form = event.target.closest('form');
  if (!form) return;
  formRevisions.set(form, (formRevisions.get(form) ?? 0) + 1);
  temporaryFeedback($('.feedback', form), '');
}

async function navigate() {
  closeEditors?.();
  automaticAction = '';
  irrigationView = null;
  plantMonitor = null;
  statusRevision++;
  const [requested, selected] = location.hash.slice(1).split('/');
  route = Object.hasOwn(titles, requested) ? requested : 'home';
  const version = ++pageVersion;
  for (const link of document.querySelectorAll('.navigation a')) {
    if (link.getAttribute('href') === '#' + route) link.setAttribute('aria-current', 'page');
    else link.removeAttribute('aria-current');
  }
  if (route === 'home') {
    homeCheckedAt = -Infinity;
    homeAutomation = [];
    recentNeedsRefresh = true;
    home();
    return;
  }
  page.innerHTML = heading(titles[route], '正在读取服务数据…');
  try {
    if (route !== 'history' && !renderManagement) {
      ({ renderManagement, refreshPlantReadings, refreshIrrigationCards, closeEditors, timeToMinute,
        confirmDefaults, restoreButton } = await import('./management.js'));
    }
    if (version !== pageVersion) return;
    if (route === 'settings') {
      await settingsPage(version);
    } else {
      if (route === 'history') {
        const configuredZones = await api('/zones?view=summary').catch(() => []);
        if (version === pageVersion) {
          zones = configuredZones;
          await historyPage(version);
        }
        return;
      }
      const tab = route === 'plants' ? 'plants' : Object.hasOwn(irrigationTabs, selected) ? selected : 'manual';
      const summary = '/zones?view=summary';
      const paths = {
        plants: { plants: '/plants', zones: summary, sensors: '/sensors', capabilities: '/capabilities', monitoring: '/monitoring/latest' },
        manual: { plants: '/plants', zones: '/zones' },
        groups: { plants: '/plants', zones: '/zones', groups: '/groups' },
        pumps: { zones: summary, pumps: '/pumps', capabilities: '/capabilities' },
        zones: { plants: '/plants', zones: '/zones?view=automation', sensors: '/sensors', pumps: '/pumps',
          monitoring: '/monitoring/latest', defaults: '/settings/defaults', recent: '/history/irrigation?latestPerZone=1' },
      };
      const data = Object.fromEntries(await Promise.all(Object.entries(paths[tab]).map(async ([key, path]) => [
        key, key === 'recent' ? await api(path).catch(() => null) : await api(path),
      ])));
      if (version !== pageVersion) return;
      plants = data.plants ?? [];
      zones = data.zones;
      data.irrigation = irrigation;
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

function stopMessage(message, tone, temporary = false) {
  const render = temporary ? temporaryFeedback : feedback;
  render($('#global-feedback'), message, tone);
  for (const output of document.querySelectorAll('.modal-stop-feedback')) render(output, message, tone);
}

async function stopAll() {
  if (stopSubmitting) return;
  const prior = stopPending;
  stopSubmitting = true;
  for (const button of document.querySelectorAll('#stop-all,.modal-stop')) button.disabled = true;
  markStopPending(true);
  statusRevision++;
  stopMessage('正在提交停止请求。');
  try {
    await api('/irrigation/stop', 'POST', {});
    stopMessage('停止请求已提交，正在确认停止和自动暂停状态。');
  } catch (error) {
    if (error.status) markStopPending(prior);
    stopMessage(error.status ? explain(error) : '连接中断，停止状态未知。请确认服务状态或重试停止。', 'error');
  } finally {
    stopSubmitting = false;
    for (const button of document.querySelectorAll('#stop-all,.modal-stop')) button.disabled = false;
    queueStatus();
  }
}
$('#stop-all').addEventListener('click', stopAll);
page.addEventListener('input', clearSettingsFeedback);
page.addEventListener('change', clearSettingsFeedback);
for (const button of document.querySelectorAll('.modal-stop')) button.addEventListener('click', stopAll);
window.addEventListener('hashchange', () => { void navigate().then(queueStatus); });
window.addEventListener('online', queueStatus);
window.addEventListener('offline', () => { statusRevision++; connectionLost(); });
window.addEventListener('pageshow', queueStatus);
document.addEventListener('visibilitychange', () => {
  if (document.hidden) {
    statusRevision++;
    clearTimeout(statusTimer);
    connectionLost('页面暂停更新，返回后将同步设备状态。');
  } else queueStatus();
});
if (stopPending) stopMessage('上次停止结果仍待设备确认。', 'warn');
void navigate().then(queueStatus);
