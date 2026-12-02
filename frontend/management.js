import { api } from './api.js';
import { automaticStateText, minuteToText, nextPlanText, remainingTime, repeatNames, scheduleText,
  soilMoisture, weekdayNames } from './presentation.js';

const $ = (query, root = document) => root.querySelector(query);
const escape = value => String(value ?? '').replace(/[&<>"']/g, ch =>
  ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[ch]);
const value = input => input === '' || input == null ? null : Number(input);
const named = (entries, id) => entries.find(item => item.id === id)?.name ?? '未关联';
const option = (id, name, selected, disabled = false) =>
  `<option value="${escape(id)}"${id === selected ? ' selected' : ''}${disabled ? ' disabled' : ''}>${escape(name)}</option>`;
const rows = (entries, selected, empty = '未关联') =>
  (empty ? option('', empty, selected == null ? '' : selected) : '') + entries.map(
    item => option(item.id, item.name, selected, item.disabled)).join('');
const navButton = (action, text, secondary = true) =>
  `<button type="button" data-edit="${action}"${secondary ?
    ` class="${action.startsWith('delete:') ? 'secondary destructive' : 'secondary'}"` : ''}>${text}</button>`;
const input = (name, title, data, attrs = '') =>
  `<label>${title}<input name="${name}" value="${escape(data)}" ${attrs}></label>`;
const choice = (name, title, items) => `<label>${title}<select name="${name}">${items}</select></label>`;
const check = (name, title, checked) =>
  `<label class="check"><input type="checkbox" name="${name}"${checked ? ' checked' : ''}>${title}</label>`;
const feedback = (el, text, tone = 'ok') => {
  el.hidden = !text;
  el.textContent = text;
  el.dataset.tone = tone;
};
const modal = $('#editor');
const form = $('form', modal);
const description = $('.description', modal);
const fields = $('.editor-fields', modal);
const save = $('.editor-save', modal);
let modalVersion = 0;
let restoreVersion = 0;
let editorRevision = 0;

function closeEditor() {
  modalVersion++;
  if (modal.open) modal.close();
}

export function closeEditors() {
  restoreVersion++;
  const restore = $('#restore-default');
  if (restore.open) restore.close();
  closeEditor();
}

$('.editor-close', modal).addEventListener('click', closeEditor);
modal.addEventListener('cancel', () => { modalVersion++; });

export function timeToMinute(text) {
  const [hour, minute] = text.split(':').map(Number);
  return hour * 60 + minute;
}

const restoreLabels = {
  sampleIntervalMs: ['传感器采集间隔', v => v / 1000 + ' 秒'],
  dashboardRefreshMs: ['首页刷新间隔', v => v / 1000 + ' 秒'],
  historySampleIntervalMs: ['监测历史保存间隔', v => v / 1000 + ' 秒'],
  utcOffsetMinutes: ['固定时区偏移', v => 'UTC' + (v < 0 ? '−' : '+') + minuteToText(Math.abs(v))],
  autoWindowEnabled: ['限制自动时段', v => v ? '启用' : '关闭'],
  autoStartMinute: ['自动开始时间', minuteToText],
  autoEndMinute: ['自动结束时间', minuteToText],
  consecutiveLowReadings: ['连续低湿采样次数', v => v + ' 次'],
};

export function restoreButton(target, current, defaults) {
  const field = restoreLabels[target];
  const hasDefault = field && defaults != null;
  return `<div class="restore-tools">${hasDefault ?
    `<small class="muted">系统默认 ${escape(field[1](defaults))}</small>` : ''}
    <button type="button" class="restore-link" data-restore="${target}"${current === defaults ? ' disabled' : ''}>
    ${field ? '恢复默认' : '恢复本类默认值'}</button></div>`;
}

export async function confirmDefaults(actions, intent, onApplied) {
  if (actions.live && !actions.live()) throw new Error('connection_lost');
  const dialog = $('#restore-default');
  if (dialog.open) return;
  const version = ++restoreVersion;
  const current = () => version === restoreVersion && (actions.current?.() ?? true);
  const preview = await api('/settings/restore', 'POST', intent);
  if (!current()) return;
  if (!preview.changed) {
    await onApplied(preview, false);
    return;
  }
  const submit = $('.restore-apply', dialog);
  const cancel = $('.restore-cancel', dialog);
  const output = $('.restore-feedback', dialog);
  $('.restore-changes', dialog).innerHTML = '<div class="restore-row"><b>参数</b><b>当前保存值</b><b>恢复后</b></div>' +
    preview.changes.map(change => {
      const [title, format] = restoreLabels[change.field];
      return `<div class="restore-row"><span>${title}</span><span>${escape(format(change.current))}</span>
        <span>${escape(format(change.defaultValue))}</span></div>`;
    }).join('');
  $('.restore-impact', dialog).textContent = '只恢复上表参数。其他已保存配置及历史会保留。' +
    (preview.requiresPause ? '设备会先保存自动暂停状态，恢复后保持暂停。' : '');
  feedback(output, '');
  submit.disabled = false;
  cancel.disabled = false;
  cancel.onclick = () => dialog.close();
  dialog.oncancel = event => { if (cancel.disabled) event.preventDefault(); };
  submit.onclick = async () => {
    if (!current()) { dialog.close(); return; }
    if (actions.live && !actions.live()) {
      feedback(output, '设备状态尚未同步，请恢复连接后再试。', 'warn');
      return;
    }
    submit.disabled = true;
    cancel.disabled = true;
    try {
      const request = { ...intent, expected: preview.expected };
      let result = await api('/settings/restore', 'POST', request);
      if (result.stage === 'pausing') {
        if (current()) feedback(output, '正在保存自动暂停状态…');
        const timeout = performance.now() + 12000;
        while (performance.now() < timeout) {
          await new Promise(resolve => setTimeout(resolve, 600));
          const state = await api('/irrigation/status');
          if (state.runtimeSaveFailed) throw new Error('save_failed');
          if (!state.automaticPaused || !state.stateReliable || state.phase !== 'idle') continue;
          result = await api('/settings/restore', 'POST', request);
          break;
        }
      }
      if (!['applied', 'unchanged'].includes(result.stage)) throw new Error('restore_unconfirmed');
      if (current()) await onApplied(preview, result.stage === 'applied');
      if (version === restoreVersion) dialog.close();
    } catch (error) {
      if (version === restoreVersion && dialog.open) {
        if (current()) feedback(output, actions.explain(error), 'error');
        cancel.disabled = false;
      }
    } finally {
      actions.sync?.();
    }
  };
  dialog.showModal();
}

function showModal(actions, title, help, content, submit, label = '保存') {
  closeEditor();
  const version = modalVersion;
  $('h2', modal).textContent = title;
  description.textContent = help;
  fields.innerHTML = content;
  const output = $('.editor-feedback', modal);
  feedback(output, '');
  const clearNotice = () => { editorRevision++; feedback(output, ''); };
  form.oninput = clearNotice;
  form.onchange = clearNotice;
  save.textContent = label;
  save.disabled = false;
  form.onsubmit = async event => {
    event.preventDefault();
    if (actions.live && !actions.live()) {
      feedback(output, '设备状态尚未同步，请恢复连接后再试。', 'warn');
      return;
    }
    save.disabled = true;
    const edits = editorRevision;
    try {
      await submit(new FormData(form));
      if (version !== modalVersion || edits !== editorRevision) return;
      closeEditor();
      await actions.reload(label === '确认删除' ? '已删除。' : '已保存。');
    } catch (error) {
      if (version === modalVersion && edits === editorRevision) feedback(output, actions.explain(error), 'error');
    } finally {
      if (version === modalVersion) save.disabled = false;
      actions.sync?.();
    }
  };
  modal.showModal();
}

function remove(actions, endpoint, item) {
  showModal(actions, '删除' + actions.label, '仍被关联的项目须先解除关系。已有灌溉记录会按原分区编号保留。',
    `<p>确认删除「${escape(item.name)}」？</p>`, () => api(endpoint + '/' + item.id, 'DELETE', {}), '确认删除');
}

function write(endpoint, item, data) {
  return item?.id ? api(endpoint + '/' + item.id, 'PUT', data) : api(endpoint, 'POST', data);
}

function plantEditor(actions, data, plant) {
  const probes = data.sensors.map(sensor => {
    const owner = data.plants.find(item => item.id !== plant.id && item.soilSensorId === sensor.id);
    return owner ? { ...sensor, name: sensor.name + '（' + owner.name + '已使用）', disabled: true } : sensor;
  });
  showModal(actions, plant.id ? '编辑植物' : '添加植物',
    '停用植物会影响自动规则。多盆共用水路时，停用一盆植物无法单独关闭它的水路。',
    input('name', '植物名称', plant.name, 'required maxlength="85"') +
    check('enabled', '启用这盆植物', plant.enabled ?? true) +
    choice('soilSensorId', '土壤探头', rows(probes, plant.soilSensorId)) +
    choice('zoneId', '灌溉分区', rows(data.zones, plant.zoneId)),
    data => write('/plants', plant, { name: data.get('name'), enabled: data.has('enabled'),
      soilSensorId: value(data.get('soilSensorId')), zoneId: value(data.get('zoneId')) }));
}

function soilChannel(capabilities, channel) {
  if (channel == null) return '未配置通道';
  const input = capabilities.soilAdc?.inputs[channel - 1];
  return '通道 ' + channel + (input == null ? '' :
    capabilities.mode === 'simulation' ? ' · 模拟 A' + input : ' · ADS1115 A' + input);
}

function pumpChannel(capabilities, channel) {
  if (channel == null) return '未配置通道';
  const gpio = capabilities.pumpGpios?.[channel - 1];
  return '通道 ' + channel + (gpio == null ? '' : ' · GPIO ' + gpio);
}

function adcVoltage(raw, scale) {
  return raw == null || !scale ? '—' : (raw * scale.voltsPerCount).toFixed(6) + ' V';
}

function sampleTime(sample) {
  if (sample?.sampledAtUtcSeconds == null) return sample?.sampledAtMs == null ? '暂无采样' : '采样时间暂不可用';
  return new Date(sample.sampledAtUtcSeconds * 1000).toLocaleString('zh-CN', { hour12: false });
}

function sensorEditor(actions, data, sensor, calibrating) {
  const scale = data.capabilities.soilAdc;
  const point = (name, title, raw) => '<fieldset class="calibration-point"><legend>' + title + '</legend>' +
    input(name + 'Raw', 'ADC 原始值', raw, 'inputmode="numeric"') +
    input(name + 'Volts', '电压（V）', raw == null || !scale ? '' : (raw * scale.voltsPerCount).toFixed(6), 'inputmode="decimal"') +
    '<p class="feedback point-feedback" role="status" hidden></p>' +
    '<button type="button" class="secondary capture" data-point="' + name + '">采集' + title + '</button></fieldset>';
  const calibration = calibrating ? '<p class="description" id="sample-feedback">等待当前原始读数…</p>' +
    '<div class="grid">' + point('dry', '干点', sensor.dryRaw) + point('wet', '湿点', sensor.wetRaw) + '</div>' +
    '<button type="button" class="secondary" id="soil-preview">查看湿度换算</button>' : '';
  const validateRaw = raw => {
    const text = raw.trim();
    if (!text) throw new Error('soil_point_required');
    if (!/^-?\d+$/.test(text)) throw new Error('soil_adc_integer');
    const count = Number(text);
    if (!scale || !Number.isSafeInteger(count) || count < scale.minRaw || count > scale.maxRaw) {
      throw new Error('soil_adc_range');
    }
    return count;
  };
  const references = values => {
    const dryRaw = validateRaw(values.get('dryRaw'));
    const wetRaw = validateRaw(values.get('wetRaw'));
    if (dryRaw === wetRaw) throw new Error('invalid_soil_calibration');
    return { dryRaw, wetRaw };
  };
  showModal(actions, calibrating ? '干湿两点标定' : sensor.id ? '编辑土壤探头' : '添加土壤探头',
    calibrating ? '读数稳定后采集干点和湿点，也可填写 ADC 原始值或电压。换算结果是土壤相对湿度指数。' :
      '选好通道并保存，再采集干点和湿点。',
    input('name', '探头名称', sensor.name, 'required maxlength="85"') +
      choice('channel', '采集通道', rows(data.capabilities.soilChannels.map(id => ({
        id, name: soilChannel(data.capabilities, id),
      })), sensor.channel, '选择通道')) + calibration,
    values => write('/sensors', sensor, {
      name: values.get('name'), channel: value(values.get('channel')),
      ...(calibrating ? references(values) : { dryRaw: sensor.dryRaw ?? null, wetRaw: sensor.wetRaw ?? null }),
    }));
  if (!calibrating) return;
  for (const name of ['dry', 'wet']) {
    const raw = form.elements[name + 'Raw'];
    const volts = form.elements[name + 'Volts'];
    const message = $('.point-feedback', raw.closest('fieldset'));
    const fromAdc = () => {
      try {
        volts.value = raw.value.trim() ? (validateRaw(raw.value) * scale.voltsPerCount).toFixed(6) : '';
        feedback(message, '');
      } catch (error) {
        volts.value = '';
        feedback(message, actions.explain(error), 'error');
      }
    };
    raw.addEventListener('input', fromAdc);
    volts.addEventListener('input', () => {
      raw.value = '';
      feedback(message, '');
      const text = volts.value.trim();
      if (!text) return;
      if (!/^[+-]?(?:\d+(?:\.\d*)?|\.\d+)$/.test(text) || !Number.isFinite(Number(text))) {
        feedback(message, actions.explain(new Error('soil_voltage_number')), 'error');
        return;
      }
      const number = Number(text);
      if (!scale || number < scale.minRaw * scale.voltsPerCount || number > scale.maxRaw * scale.voltsPerCount) {
        feedback(message, actions.explain(new Error('soil_voltage_range')), 'error');
        return;
      }
      raw.value = Math.round(number / scale.voltsPerCount);
    });
    volts.addEventListener('blur', () => { if (raw.value) fromAdc(); });
  }

  const version = modalVersion;
  const update = async () => {
    const sample = await api('/sensors/' + sensor.id + '/sample');
    if (version === modalVersion) {
      $('#sample-feedback').textContent = (sample.rawAdcCounts ?? '—') + ' ADC · ' +
        adcVoltage(sample.rawAdcCounts, scale) + ' · ' + actions.reading(sample.status) + ' · ' + sampleTime(sample) +
        (sample.captureEligible ? ' · 可采集' : ' · 当前不可采集');
    }
    return sample;
  };
  const output = $('.editor-feedback', modal);
  update().catch(error => { if (version === modalVersion) feedback(output, actions.explain(error), 'error'); });
  form.querySelectorAll('.capture').forEach(button => button.addEventListener('click', async () => {
    if (Number(form.elements.channel.value) !== sensor.channel || !sensor.channel) {
      feedback(output, '请先保存所选通道，再采集参考值。', 'warn');
      return;
    }
    button.disabled = true;
    const edits = editorRevision;
    const currentEditor = () => version === modalVersion && edits === editorRevision;
    try {
      const baseline = await update();
      if (!currentEditor()) return;
      feedback(output, '等待下一次有效采样…');
      const deadline = performance.now() + 12000;
      while (currentEditor() && performance.now() < deadline) {
        await new Promise(resolve => setTimeout(resolve, 500));
        if (!currentEditor()) return;
        const current = await update();
        if (!currentEditor()) return;
        if (current.captureEligible && current.sampledAtMs != null &&
            (baseline.sampledAtMs == null || current.sampledAtMs > baseline.sampledAtMs)) {
          const field = form.elements[button.dataset.point + 'Raw'];
          field.value = current.rawAdcCounts;
          field.dispatchEvent(new Event('input'));
          feedback(output, '已采集新读数。');
          return;
        }
      }
      if (currentEditor()) feedback(output, '尚未收到有效的新读数。可等下一次采样或手动填写。', 'warn');
    } catch (error) {
      if (currentEditor()) feedback(output, actions.explain(error), 'error');
    } finally { button.disabled = false; }
  }));
  $('#soil-preview').addEventListener('click', async () => {
    const edits = editorRevision;
    const currentEditor = () => version === modalVersion && edits === editorRevision;
    try {
      if (Number(form.elements.channel.value) !== sensor.channel) {
        feedback(output, '请先保存所选通道，再用当前读数预览。', 'warn');
        return;
      }
      const points = references(new FormData(form));
      const sample = await update();
      if (!currentEditor()) return;
      if (!sample.captureEligible) {
        feedback(output, '需要有效的原始读数才能预览湿度。', 'warn');
        return;
      }
      const result = await api('/sensors/calibration', 'POST', { rawAdcCounts: sample.rawAdcCounts, ...points });
      if (currentEditor() && result.relativeMoisturePercent != null) {
        feedback(output, '土壤相对湿度指数 ' + Number(result.relativeMoisturePercent.toFixed(1)) +
          '% · ' + actions.reading(result.status));
      }
    } catch (error) {
      if (currentEditor()) feedback(output, actions.explain(error), 'error');
    }
  });
}

function pumpEditor(actions, data, pump) {
  showModal(actions, pump.id ? '编辑或标定水泵' : '添加水泵',
    '可直接填入已知流量，或用收集量和运行时长计算。' +
    (data.capabilities.mode === 'simulation' ? '这些参数用于模拟水泵。' : ''),
    input('name', '水泵名称', pump.name, 'required maxlength="85"') +
    choice('channel', '水泵通道', rows(data.capabilities.pumpChannels.map(id => ({
      id, name: pumpChannel(data.capabilities, id),
    })), pump.channel, '选择通道')) +
    '<div class="grid">' +
    input('collected', '标定收集量 (mL)', '', 'type="number" min=".01" step="any"') +
    input('calibration', '标定时长 (秒)', '', 'type="number" min=".001" step="any"') + '</div>' +
    '<button type="button" class="secondary" id="pump-preview">计算流量</button>' +
    input('flowMlPerMin', '标定流量 (mL/min)', pump.flowMlPerMin, 'type="number" min=".001" step="any"') +
    '<div class="grid">' +
    input('minDuration', '最短有效运行 (秒)', pump.minDurationMs == null ? '' : pump.minDurationMs / 1000,
      'type="number" min=".001" step=".001"') +
    input('maxDuration', '最长允许运行 (秒)', pump.maxDurationMs == null ? '' : pump.maxDurationMs / 1000,
      'type="number" min=".001" step=".001"') + '</div>' +
    '<p class="description">最短时间是水泵能有效启动并适合供水控制的时间，剂量太小可能达不到。最长时间用于限制一次连续供水。已有实测参数可继续使用。</p>' +
    '<p class="metric" id="pump-estimates" aria-live="polite"></p>',
    fields => write('/pumps', pump, {
      name: fields.get('name'), channel: value(fields.get('channel')), flowMlPerMin: value(fields.get('flowMlPerMin')),
      minDurationMs: fields.get('minDuration') ? Math.round(Number(fields.get('minDuration')) * 1000) : null,
      maxDurationMs: fields.get('maxDuration') ? Math.round(Number(fields.get('maxDuration')) * 1000) : null,
    }));
  const version = modalVersion;
  const update = () => {
    const flow = value(form.elements.flowMlPerMin.value);
    const bounds = ['minDuration', 'maxDuration'].map(key => value(form.elements[key].value));
    $('#pump-estimates').textContent = flow > 0 && Number.isFinite(flow)
      ? quantity(flow, ' mL/min') + ' · ' + quantity(flow / 60, ' mL/s') +
        ' · 最短估算 ' + quantity(bounds[0] > 0 ? flow * bounds[0] / 60 : null, ' mL') +
        ' · 最长估算 ' + quantity(bounds[1] > 0 ? flow * bounds[1] / 60 : null, ' mL')
      : '填写流量后显示估算供水量。';
  };
  for (const key of ['flowMlPerMin', 'minDuration', 'maxDuration']) form.elements[key].addEventListener('input', update);
  update();
  $('#pump-preview').addEventListener('click', async () => {
    const edits = editorRevision;
    const currentEditor = () => version === modalVersion && edits === editorRevision;
    try {
      const result = await api('/pumps/calibration', 'POST', {
        collectedVolumeMl: Number(form.elements.collected.value), durationMs: Number(form.elements.calibration.value) * 1000,
      });
      if (!currentEditor()) return;
      form.elements.flowMlPerMin.value = result.flowMlPerMin;
      update();
      feedback($('.editor-feedback', modal), '已计算，保存后生效。');
    } catch (error) {
      if (currentEditor()) feedback($('.editor-feedback', modal), actions.explain(error), 'error');
    }
  });
}

const autoModes = { off: '关闭', scheduled: '定时灌溉', smart: '智能灌溉' };
function zoneEditor(actions, data, zone) {
  const rule = zone.rule ?? {};
  const representatives = data.sensors.filter(sensor => data.plants.some(plant =>
    plant.enabled && plant.zoneId === zone.id && plant.soilSensorId === sensor.id));
  showModal(actions, zone.id ? '编辑分区和规则' : '添加分区',
    '植物关联探头用于监测该植物湿度。分区的智能判断探头用于决定该分区是否触发智能灌溉，须选自本分区已启用植物的探头。',
    input('name', '分区名称', zone.name, 'required maxlength="85"') +
    `<label>水泵<select name="pumpId" required>${rows(data.pumps, zone.pumpId, '选择水泵')}</select></label>` +
    choice('representativeSensorId', '分区智能判断探头', rows(representatives, zone.representativeSensorId)) +
    '<div class="grid">' + input('singleLimitMl', '单次上限 (mL)', rule.singleLimitMl, 'type="number" min="1"') +
    input('dailyLimitMl', '每日上限 (mL)', rule.dailyLimitMl, 'type="number" min="1"') + '</div>' +
    choice('autoMode', '自动灌溉模式', Object.entries(autoModes).map(([key, title]) =>
      option(key, title, rule.autoMode ?? 'off')).join('')) +
    '<section id="schedule-fields"><h3>定时计划</h3><div id="schedule-rows"></div>' +
    '<button type="button" class="secondary" id="add-schedule">添加时刻</button></section>' +
    '<section id="smart-fields"><h3>智能触发</h3><div class="grid">' +
    input('lowMoisturePercent', '低湿度阈值 (%)', rule.lowMoisturePercent, 'type="number" min="0" max="100" step="any"') +
    '<div>' + input('consecutiveLowReadings', '连续低湿次数',
      rule.consecutiveLowReadings ?? data.defaults.consecutiveLowReadings, 'type="number" min="1" required') +
    (zone.id ? restoreButton('consecutiveLowReadings', rule.consecutiveLowReadings, data.defaults.consecutiveLowReadings) : '') + '</div>' +
    input('smartDoseMl', '每次灌溉剂量 (mL)', rule.smartDoseMl, 'type="number" min="1"') +
    input('cooldown', '冷却时间 (秒)', rule.cooldownMs == null ? '' : rule.cooldownMs / 1000,
      'type="number" min=".001" step=".001"') + '</div></section>',
    values => write('/zones', zone, {
      name: values.get('name'), pumpId: Number(values.get('pumpId')),
      representativeSensorId: value(values.get('representativeSensorId')),
      rule: { autoMode: values.get('autoMode'), singleLimitMl: value(values.get('singleLimitMl')),
        dailyLimitMl: value(values.get('dailyLimitMl')), lowMoisturePercent: value(values.get('lowMoisturePercent')),
        consecutiveLowReadings: Number(values.get('consecutiveLowReadings')), smartDoseMl: value(values.get('smartDoseMl')),
        cooldownMs: values.get('cooldown') ? Math.round(Number(values.get('cooldown')) * 1000) : null,
        schedule: values.get('autoMode') !== 'scheduled' ? (rule.schedule ?? []) :
          [...form.querySelectorAll('.schedule-row')].map(row => {
            const repeat = $('.schedule-repeat', row).value;
            const entry = { minuteOfDay: timeToMinute($('.schedule-time', row).value),
              targetVolumeMl: value($('.schedule-dose', row).value), repeat };
            if (repeat === 'once' || repeat === 'interval') entry.startDate = $('.schedule-date', row).value;
            if (repeat === 'weekly') entry.weekdays = [...row.querySelectorAll('.weekday input:checked')]
              .reduce((mask, day) => mask | Number(day.value), 0);
            if (repeat === 'interval') entry.intervalDays = Number($('.schedule-interval', row).value);
            return entry;
          }) },
    }));
  const restore = $('[data-restore]', form);
  if (restore) restore.onclick = async () => {
    const version = modalVersion;
    const edits = editorRevision;
    const field = form.elements.consecutiveLowReadings;
    const before = field.value;
    const current = () => version === modalVersion && edits === editorRevision;
    try {
      await confirmDefaults({ ...actions, current }, { target: restore.dataset.restore, zoneId: zone.id }, async (_, changed) => {
        const updated = await api('/zones/' + zone.id + '/rule');
        if (version !== modalVersion) return;
        rule.consecutiveLowReadings = updated.consecutiveLowReadings;
        if (field.value === before) field.value = updated.consecutiveLowReadings;
        restore.disabled = updated.consecutiveLowReadings === data.defaults.consecutiveLowReadings;
        if (changed && current()) feedback($('.editor-feedback', modal), '已恢复连续低湿采样次数。');
      });
    } catch (error) {
      if (current()) feedback($('.editor-feedback', modal), actions.explain(error), 'error');
    }
  };
  const add = (item = {}) => {
    const row = document.createElement('div');
    row.className = 'schedule-row';
    row.innerHTML = `<label class="repeat-label">重复方式<select class="schedule-repeat">
        ${Object.entries(repeatNames).map(([key, title]) => option(key, title, item.repeat ?? 'daily')).join('')}</select></label>
      <button type="button" class="secondary">移除</button>
      <label>灌溉时刻<input class="schedule-time" type="time" value="${item.minuteOfDay == null ? '' : minuteToText(item.minuteOfDay)}"></label>
      <label>水量&nbsp;(mL)<input class="schedule-dose" type="number" min="1" value="${escape(item.targetVolumeMl)}"></label>
      <label class="date-label"><span>开始日期</span><input class="schedule-date" type="date" min="0001-01-01" max="9999-12-31" value="${escape(item.startDate)}"></label>
      <label><span>间隔天数</span><input class="schedule-interval" type="number" min="1" max="65535" value="${escape(item.intervalDays || '')}"></label>
      <fieldset class="weekday"><legend>选择星期</legend>${weekdayNames.map((day, i) =>
        `<label class="check"><input type="checkbox" value="${1 << i}" ${item.weekdays & (1 << i) ? 'checked' : ''}>周${day}</label>`).join('')}</fieldset>`;
    $('button', row).onclick = () => { row.remove(); form.dispatchEvent(new Event('input')); };
    row.addEventListener('change', () => adjustScheduleRow(row));
    $('#schedule-rows').append(row);
    adjustScheduleRow(row);
  };
  const adjustScheduleRow = row => {
    const required = form.elements.autoMode.value === 'scheduled';
    const repeat = $('.schedule-repeat', row).value;
    const date = $('.schedule-date', row);
    const interval = $('.schedule-interval', row);
    const days = $('.weekday', row);
    date.closest('label').hidden = repeat !== 'once' && repeat !== 'interval';
    $('.date-label span', row).textContent = repeat === 'once' ? '执行日期' : '起始日期';
    interval.closest('label').hidden = repeat !== 'interval';
    days.hidden = repeat !== 'weekly';
    date.disabled = !required || date.closest('label').hidden;
    interval.disabled = !required || interval.closest('label').hidden;
    date.required = !date.disabled;
    interval.required = !interval.disabled;
    $('input', days).setCustomValidity(required && !days.hidden && !$('.weekday input:checked', row) ? '至少选择一个星期。' : '');
    for (const input of row.querySelectorAll('.schedule-time, .schedule-dose')) {
      input.disabled = !required;
      input.required = required;
    }
  };
  (rule.schedule ?? []).forEach(add);
  $('#add-schedule').onclick = () => { add(); form.dispatchEvent(new Event('input')); };
  const adjust = () => {
    const mode = form.elements.autoMode.value;
    $('#schedule-fields').hidden = mode !== 'scheduled';
    $('#smart-fields').hidden = mode !== 'smart';
    form.querySelectorAll('.schedule-row').forEach(adjustScheduleRow);
  };
  form.elements.autoMode.onchange = adjust;
  adjust();
}

function groupEditor(actions, data, group) {
  const members = [...(group.zoneIds ?? [])];
  showModal(actions, group.id ? '编辑灌溉分组' : '添加灌溉分组',
    '至少选择两个不同的分区。运行时由上往下依次灌溉，剂量在启动前填写。',
    input('name', '分组名称', group.name, 'required maxlength="85"') +
    '<div id="ordered-zones"></div><div class="inline chooser">' +
    choice('newZone', '加入分区', rows(data.zones, null, '选择分区')) +
    '<button id="add-member" class="secondary" type="button">加入</button></div>',
    values => write('/groups', group, { name: values.get('name'), zoneIds: members }));
  const update = () => {
    $('#ordered-zones').innerHTML = members.map((id, index) => `<div class="member"><span>${index + 1}. ${escape(named(data.zones, id))}</span>
      <button type="button" class="secondary" data-index="${index}" data-move="-1"${index ? '' : ' disabled'}>上移</button>
      <button type="button" class="secondary" data-index="${index}" data-move="1"${index < members.length - 1 ? '' : ' disabled'}>下移</button>
      <button type="button" class="secondary" data-index="${index}" data-move="0">移除</button></div>`).join('');
  };
  $('#ordered-zones').onclick = event => {
    const button = event.target.closest('button[data-index]');
    if (!button) return;
    const index = Number(button.dataset.index);
    const delta = Number(button.dataset.move);
    const [id] = members.splice(index, 1);
    if (delta) members.splice(index + delta, 0, id);
    update();
  };
  $('#add-member').onclick = () => {
    const id = Number(form.elements.newZone.value);
    if (id && !members.includes(id)) members.push(id);
    update();
  };
  update();
}

const quantity = (number, unit = '') => number == null || !Number.isFinite(Number(number)) ? '—' :
  Number(Number(number).toFixed(3)) + unit.replace(/^ /, '\u00a0');
const statusBadge = (text, tone = 'neutral') => "<span class=\"badge\" data-tone=\"" + tone + "\">" + escape(text) + "</span>";
const card = (name, state, summary, buttons) => "<article class=\"card business-card\"><div class=\"card-title\"><h3>" +
  escape(name) + "</h3>" + state + "</div><div class=\"card-summary\">" + summary +
  "</div><div class=\"actions\">" + buttons + "</div></article>";

function readingMetric(sample, readingName) {
  const percent = sample?.relativeMoisturePercent;
  const state = sample?.status ?? 'missing';
  const valid = state === 'valid' && percent != null;
  const outside = state === 'out_of_range' && percent != null;
  return '<div class="stat-row"><strong class="reading">' + (valid || outside ? soilMoisture(percent) : '—') +
    '</strong>' + statusBadge(readingName(state), valid ? 'ok' :
      state === 'acquisition_failed' || state === 'invalid' ? 'error' : 'warn') + '</div>' +
    (valid ? '<progress max="100" value="' + percent + '" aria-label="土壤相对湿度指数"></progress>' : '');
}

function sampleFor(monitoring, id) {
  return monitoring?.soil?.find(row => row.sensorId === id);
}

function probeReadout(sample, scale) {
  const raw = sample?.rawAdcCounts;
  return '原始值 ' + quantity(raw, ' ADC') + ' · ' + adcVoltage(raw, scale) + ' · ' + sampleTime(sample);
}

export function refreshPlantReadings(plants, monitoring, readingName, capabilities) {
  for (const plant of plants) {
    const el = $('[data-plant-reading="' + plant.id + '"]');
    if (!el) continue;
    el.innerHTML = plant.soilSensorId == null ? statusBadge('未绑定探头') :
      readingMetric(sampleFor(monitoring, plant.soilSensorId), readingName);
  }
  for (const el of document.querySelectorAll('[data-probe-reading], [data-probe-raw], [data-probe-time]')) {
    const sample = sampleFor(monitoring, Number(el.dataset.probeReading ?? el.dataset.probeRaw ?? el.dataset.probeTime));
    if (el.dataset.probeReading) el.innerHTML = readingMetric(sample, readingName);
    else el.textContent = el.dataset.probeTime ? sampleTime(sample) : probeReadout(sample, capabilities.soilAdc);
  }
}

function zoneInformation(zone, data) {
  const rule = zone.rule;
  const sample = sampleFor(data.monitoring, zone.representativeSensorId);
  const record = data.recent?.records?.find(row => row.zoneId === zone.id);
  const result = { completed: '已完成', stopped: '已停止', failed: '执行失败', unknown: '结果未知' };
  const names = data.plants.filter(plant => plant.zoneId === zone.id).map(plant => plant.name);
  const safeRemaining = zone.remainingMl == null ? '额度暂不可用' : '可用 ' + zone.remainingMl + ' mL';
  const quota = '<p class="metric">' + safeRemaining + '</p><p class="description">已用 ' +
    quantity(zone.usedMl, ' mL') + ' · 预留 ' + quantity(zone.reservedMl, ' mL') + ' · 每日上限 ' +
    quantity(zone.dailyLimitMl, ' mL') + ' · 单次上限 ' + quantity(zone.singleLimitMl, ' mL') + '</p>';
  const progress = zone.usedMl != null && zone.dailyLimitMl > 0
    ? '<progress aria-label="今日已用额度" value="' + Math.min(zone.usedMl, zone.dailyLimitMl) + '" max="' +
      zone.dailyLimitMl + '"></progress>' : '';
  const runtime = data.live ? zone.autoRuntime : null;
  const automatic = zone.autoMode === 'off' ? '<p class="description">仅手动灌溉</p>' :
    automaticInformation(zone, sample, runtime, data.irrigation);
  const controller = data.live && data.irrigation?.active?.zoneId === zone.id && runtime?.state !== 'executing' ?
    '<p class="description">正在处理本分区灌溉。</p>' : '';
  const last = record ? (record.startedAtUtcSeconds == null ? '时间未知' :
    sampleTime({ sampledAtUtcSeconds: record.startedAtUtcSeconds })) + ' · ' + (result[record.result] ?? '结果未知') :
    data.recent?.records ? '查询范围内暂无记录' : '记录暂不可读';
  return quota + progress + controller + automatic +
    '<p class="description">关联植物 ' + names.length + ' 盆 · ' + escape(names.join('、') || '未关联') +
    '<br>水泵 ' + escape(named(data.pumps, zone.pumpId)) + ' · 智能判断探头 ' +
    escape(named(data.sensors, zone.representativeSensorId)) + '<br>最近灌溉 ' + escape(last) + '</p>';
}

function automaticInformation(zone, sample, runtime, irrigation) {
  const rule = zone.rule;
  const configured = zone.autoRuntime;
  const timeZone = configured ? `<p class="description">固定时区 UTC${configured.utcOffsetMinutes < 0 ? '−' : '+'}${minuteToText(Math.abs(configured.utcOffsetMinutes))}
    · ${configured.windowEnabled ? `允许 ${minuteToText(configured.startMinute)} 至 ${minuteToText(configured.endMinute)}` : '全天允许'}</p>` : '';
  const state = `<p class="description"><strong>${automaticStateText(runtime, irrigation)}</strong></p>`;
  if (zone.autoMode === 'scheduled') {
    const slots = [], expired = [];
    const onceLabels = { active: '处理中', queued: '等待执行', time_unknown: '等待可信时间' };
    for (const entry of rule.schedule ?? []) {
      const once = entry.repeat === 'once' ? runtime?.onceStates?.[entry.minuteOfDay] ?? 'time_unknown' : 'scheduled';
      const text = escape(scheduleText(entry));
      if (once === 'expired') expired.push(`<li>${text}</li>`);
      else slots.push(`<li>${text}${onceLabels[once] ? ' · ' + onceLabels[once] : ''}</li>`);
    }
    const next = nextPlanText(runtime);
    return `${slots.length ? `<ul class="schedule-list">${slots.join('')}</ul>` :
      expired.length ? '' : '<p class="description">尚未设置定时时刻</p>'}
      ${expired.length ? `<p class="description">已过期的单次计划</p><ul class="schedule-list expired-schedules">${expired.join('')}</ul>` : ''}
      ${timeZone}${state}${next ? `<p class="description">下一计划 <strong>${next}</strong><br>实际执行取决于届时的设备状态、额度和保护条件。</p>` :
        (runtime?.state === 'schedule' ? '<p class="description">暂无未来计划</p>' : '')}`;
  }
  const moisture = runtime && sample?.status === 'valid' ? soilMoisture(sample.relativeMoisturePercent) : '—';
  return `<p class="description rule-facts"><span>当前有效湿度 ${moisture}</span><span>低湿阈值 ${quantity(rule.lowMoisturePercent, '%')}</span>
      <span>每次 ${quantity(rule.smartDoseMl, ' mL')}</span><span>冷却设置 ${quantity(rule.cooldownMs == null ? null : rule.cooldownMs / 1000, ' 秒')}</span></p>
    ${timeZone}${state}${runtime?.coolingMs == null ? '' : `<p class="description">冷却剩余约 ${remainingTime(runtime.coolingMs / 1000)}</p>`}
    <p class="description">连续低湿 ${runtime?.lowReadings == null ? '—' : runtime.lowReadings} / ${rule.consecutiveLowReadings} 次</p>
    ${runtime?.lowReadings == null ? '' : `<progress aria-label="连续低湿度检测" value="${runtime.lowReadings}" max="${rule.consecutiveLowReadings}"></progress>`}
    ${runtime?.nextSampleMs == null ? '' : `<p class="description">预计约 ${remainingTime(runtime.nextSampleMs / 1000)} 后采样</p>`}`;
}

function pumpInformation(pump, data) {
  const irrigation = data.irrigation;
  const current = irrigation?.active && data.zones.some(zone => zone.id === irrigation.active.zoneId && zone.pumpId === pump.id);
  const control = !data.live ? '输出状态待同步' : irrigation?.outputAvailable === false ? '水泵控制暂不可用' :
    current && irrigation.phase === 'running' ? '控制输出中' :
    current ? '正在处理运行请求' : irrigation?.pumpsVerifiedOff ? '控制器空闲' : '输出状态待确认';
  return '<p class="metric">' + (pump.flowMlPerMin == null ? '流量未标定' : quantity(pump.flowMlPerMin, ' mL/min')) +
    '</p><p class="description">' + pumpChannel(data.capabilities, pump.channel) + ' · ' + control +
    '<br>每秒估算 ' + quantity(pump.flowMlPerMin == null ? null : pump.flowMlPerMin / 60, ' mL/s') +
    ' · 运行 ' + quantity(pump.minDurationMs == null ? null : pump.minDurationMs / 1000, ' 秒') + ' 至 ' +
    quantity(pump.maxDurationMs == null ? null : pump.maxDurationMs / 1000, ' 秒') +
    '<br>单次最长估算 ' + quantity(pump.flowMlPerMin == null || pump.maxDurationMs == null ? null :
      pump.flowMlPerMin * pump.maxDurationMs / 60000, ' mL') + ' · 关联分区 ' +
    escape(data.zones.find(zone => zone.pumpId === pump.id)?.name ?? '未关联') + '</p>';
}

export function refreshIrrigationCards(data) {
  for (const zone of data.zones) {
    const target = $('[data-zone-card="' + zone.id + '"]');
    if (target) target.innerHTML = zoneInformation(zone, data);
  }
  for (const pump of data.pumps) {
    const target = $('[data-pump-card="' + pump.id + '"]');
    if (target) target.innerHTML = pumpInformation(pump, data);
  }
}

export function renderManagement(holder, kind, data, actions) {
  const definitions = {
    plants: ['/plants', '植物', data.plants, plantEditor],
    sensors: ['/sensors', '土壤探头', data.sensors, sensorEditor],
    zones: ['/zones', '分区', data.zones, zoneEditor],
    groups: ['/groups', '分组', data.groups, groupEditor],
    pumps: ['/pumps', '水泵', data.pumps, pumpEditor],
  };
  const [endpoint, label, entries, edit] = definitions[kind];
  actions = { ...actions, label };
  holder.innerHTML = `<div class="stat-row section"><h2>${label}</h2>${navButton('add', '添加' + label, false)}</div>
    <div class="grid section">${entries.map(item => {
      let summary;
      let state = '';
      let buttons = navButton('edit:' + item.id, kind === 'pumps' ? '编辑与标定' : '编辑');
      if (kind === 'plants') {
        const probe = data.sensors.find(entry => entry.id === item.soilSensorId);
        state = statusBadge(item.enabled ? '已启用' : '已停用', item.enabled ? 'ok' : 'neutral');
        summary = `<div data-plant-reading="${item.id}">${probe ?
          readingMetric(sampleFor(data.monitoring, probe.id), actions.reading) : statusBadge('未绑定探头')}</div>
          <p class="description">探头 ${escape(probe?.name ?? '未关联')} · 分区 ${escape(named(data.zones, item.zoneId))}</p>`;
        if (probe) buttons += navButton('sensor:' + probe.id, '标定');
        else buttons += '<a class="button secondary" href="#plants/probes">管理探头</a>';
        buttons += navButton('toggle:' + item.id, item.enabled ? '停用' : '启用');
      } else if (kind === 'sensors') {
        const probe = sampleFor(data.monitoring, item.id);
        const scale = data.capabilities.soilAdc;
        const plant = data.plants.find(entry => entry.soilSensorId === item.id);
        const uses = data.zones.filter(zone => zone.representativeSensorId === item.id);
        state = statusBadge(item.channel == null ? '未配置' : item.dryRaw == null ? '未标定' : '已标定',
          item.dryRaw == null ? 'neutral' : 'ok');
        summary = `<div data-probe-reading="${item.id}">${readingMetric(probe, actions.reading)}</div>
          <p class="description">${soilChannel(data.capabilities, item.channel)} · <span data-probe-time="${item.id}">${sampleTime(probe)}</span>
          <br>植物 ${escape(plant?.name ?? '未关联')} · 分区 ${escape(named(data.zones, plant?.zoneId))}
          ${uses.length ? '<br>用于智能判断 ' + escape(uses.map(zone => zone.name).join('、')) : ''}</p>
          <details><summary>原始读数与干湿点</summary>
          <p data-probe-raw="${item.id}" class="description">${probeReadout(probe, scale)}</p>
          <p class="description">干点 ${quantity(item.dryRaw, ' ADC')} · ${adcVoltage(item.dryRaw, scale)}
          <br>湿点 ${quantity(item.wetRaw, ' ADC')} · ${adcVoltage(item.wetRaw, scale)}</p></details>`;
        buttons += navButton('sensor:' + item.id, '标定');
        if (uses.length) buttons += '<a class="button secondary" href="#irrigation/zones">查看分区规则</a>';
      } else if (kind === 'zones') {
        state = statusBadge(item.autoMode === 'off' ? '仅手动' : autoModes[item.autoMode]);
        summary = `<div data-zone-card="${item.id}">${zoneInformation(item, data)}</div>`;
        buttons = navButton('edit:' + item.id, '编辑规则') +
          `<a class="button secondary" href="#irrigation/${item.id}">手动灌溉</a>`;
      } else if (kind === 'groups') {
        state = statusBadge(item.zoneIds.length + ' 个分区');
        const members = item.zoneIds.map(id => {
          const plants = data.plants.filter(plant => plant.zoneId === id).map(plant => plant.name);
          return '<li>' + escape(named(data.zones, id)) + ' · ' + escape(plants.join('、') || '暂无植物') + '</li>';
        });
        summary = '<ol class="member-list">' + members.join('') + '</ol>';
        buttons += navButton('run:' + item.id, '填写各区水量');
      } else {
        state = statusBadge(item.flowMlPerMin == null ? '未标定' : '已标定', item.flowMlPerMin == null ? 'neutral' : 'ok');
        summary = `<div data-pump-card="${item.id}">${pumpInformation(item, data)}</div>`;
      }
      buttons += navButton('delete:' + item.id, '删除');
      return card(item.name, state, summary, buttons);
    }).join('') || '<p class="muted">还没有' + label + '。点击上方按钮添加。</p>'}</div>`;
  holder.onclick = async event => {
    const button = event.target.closest('[data-edit]');
    if (!button) return;
    const [action, key] = button.dataset.edit.split(':');
    const id = Number(key);
    const item = entries.find(item => item.id === id);
    if (action === 'run') {
      const group = document.getElementById('group-run-' + id);
      group?.scrollIntoView({ block: 'center' });
      group?.querySelector('input')?.focus({ preventScroll: true });
    }
    if (action === 'add' || action === 'edit') edit(actions, data, item ?? {});
    if (action === 'delete' && item) {
      const uses = kind === 'sensors' ? data.zones.filter(zone => zone.representativeSensorId === item.id) : [];
      if (uses.length) actions.notify('此探头正用于' + uses.map(zone => '「' + zone.name + '」').join('、') +
        '的智能判断，请先在分区规则中清除或更换探头。', 'warn');
      else remove(actions, endpoint, item);
    }
    if (action === 'sensor') sensorEditor(actions, data, data.sensors.find(entry => entry.id === id), true);
    if (action === 'toggle' && item) {
      button.disabled = true;
      try {
        await write(endpoint, item, { name: item.name, enabled: !item.enabled, soilSensorId: item.soilSensorId, zoneId: item.zoneId });
        await actions.reload(item.enabled ? '植物已停用，共用水路按分区运行。' : '植物已启用。');
      } catch (error) {
        actions.notify(actions.explain(error), 'error');
      } finally { button.disabled = false; }
    }
  };
}
