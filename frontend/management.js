import { api } from './api.js';

const $ = (query, root = document) => root.querySelector(query);
const escape = value => String(value ?? '').replace(/[&<>"']/g, ch =>
  ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' })[ch]);
const value = input => input === '' || input == null ? null : Number(input);
const named = (entries, id) => entries.find(item => item.id === id)?.name ?? '未关联';
const option = (id, name, selected) =>
  `<option value="${escape(id)}"${id === selected ? ' selected' : ''}>${escape(name)}</option>`;
const rows = (entries, selected, empty = '未关联') =>
  (empty ? option('', empty, selected == null ? '' : selected) : '') + entries.map(
    item => option(item.id, item.name, selected)).join('');
const navButton = (action, text, secondary = true) =>
  `<button type="button" data-edit="${action}"${secondary ? ' class="secondary"' : ''}>${text}</button>`;
const input = (name, title, data, attrs = '') =>
  `<label>${title}<input name="${name}" value="${escape(data)}" ${attrs}></label>`;
const choice = (name, title, items) => `<label>${title}<select name="${name}">${items}</select></label>`;
const check = (name, title, checked) =>
  `<label class="check"><input type="checkbox" name="${name}"${checked ? ' checked' : ''}>${title}</label>`;
const channels = (entries, selected) => rows(entries.map(id => ({ id, name: '通道 ' + id })), selected, '选择通道');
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

$('.editor-close', modal).addEventListener('click', () => modal.close());
modal.addEventListener('close', () => { modalVersion++; });

export function minuteToText(minute) {
  return String(Math.floor(minute / 60)).padStart(2, '0') + ':' + String(minute % 60).padStart(2, '0');
}
export function timeToMinute(text) {
  const [hour, minute] = text.split(':').map(Number);
  return hour * 60 + minute;
}

function showModal(actions, title, help, content, submit, label = '保存') {
  if (modal.open) modal.close();
  modalVersion++;
  $('h2', modal).textContent = title;
  description.textContent = help;
  fields.innerHTML = content;
  const output = $('.editor-feedback', modal);
  feedback(output, '');
  save.textContent = label;
  save.disabled = false;
  form.onsubmit = async event => {
    event.preventDefault();
    save.disabled = true;
    try {
      await submit(new FormData(form));
      modal.close();
      await actions.reload(label === '确认删除' ? '已删除。' : '已保存。');
    } catch (error) {
      feedback(output, actions.explain(error), 'error');
    } finally {
      save.disabled = false;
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
  showModal(actions, plant.id ? '编辑植物' : '添加植物',
    '停用植物会影响自动规则。多盆共用水路时，停用一盆植物无法单独关闭它的水路。',
    input('name', '植物名称', plant.name, 'required maxlength="85"') +
    check('enabled', '启用这盆植物', plant.enabled ?? true) +
    choice('soilSensorId', '土壤探头', rows(data.sensors, plant.soilSensorId)) +
    choice('zoneId', '灌溉分区', rows(data.zones, plant.zoneId)),
    data => write('/plants', plant, { name: data.get('name'), enabled: data.has('enabled'),
      soilSensorId: value(data.get('soilSensorId')), zoneId: value(data.get('zoneId')) }));
}

function sensorEditor(actions, data, sensor, calibrating) {
  const calibration = calibrating ? `<p class="description" id="sample-feedback">等待当前原始读数…</p>
    <div class="grid"><div>${input('dryRaw', '干燥参考值（ADC）', sensor.dryRaw, 'type="number" required')}
    <button type="button" class="secondary capture" data-point="dryRaw">采集干点</button></div>
    <div>${input('wetRaw', '湿润参考值（ADC）', sensor.wetRaw, 'type="number" required')}
    <button type="button" class="secondary capture" data-point="wetRaw">采集湿点</button></div></div>
    <button type="button" class="secondary" id="soil-preview">计算换算预览</button>` : '';
  showModal(actions, calibrating ? '干湿两点标定' : sensor.id ? '编辑土壤探头' : '添加土壤探头',
    calibrating ? '待读数稳定后分别采集干点和湿点，也可以手动填写。结果是土壤相对湿度指数。' :
      '选择一个可用通道。新探头可以先保存，再完成湿度标定。',
    input('name', '探头名称', sensor.name, 'required maxlength="85"') +
      `<label>采集通道<select name="channel" required>${channels(data.capabilities.soilChannels, sensor.channel)}</select></label>` + calibration,
    values => write('/sensors', sensor, {
      name: values.get('name'), channel: value(values.get('channel')),
      dryRaw: calibrating ? value(values.get('dryRaw')) : sensor.dryRaw ?? null,
      wetRaw: calibrating ? value(values.get('wetRaw')) : sensor.wetRaw ?? null,
    }));
  if (!calibrating) return;
  const version = modalVersion;
  const update = async () => {
    const sample = await api('/sensors/' + sensor.id + '/sample');
    if (version === modalVersion) {
      $('#sample-feedback').textContent = '原始读数 ' + (sample.rawAdcCounts ?? '—') + ' ADC · ' +
        actions.reading(sample.status) + (sample.captureEligible ? ' · 可以采集原始值' : '');
    }
    return sample;
  };
  const output = $('.editor-feedback', modal);
  update().catch(error => feedback(output, actions.explain(error), 'error'));
  form.querySelectorAll('.capture').forEach(button => button.addEventListener('click', async () => {
    if (Number(form.elements.channel.value) !== sensor.channel || !sensor.channel) {
      feedback(output, '请先保存已选通道，再采集参考值。', 'warn');
      return;
    }
    button.disabled = true;
    try {
      const baseline = await update();
      feedback(output, '等待下一次有效采样…');
      const deadline = performance.now() + 12000;
      while (version === modalVersion && performance.now() < deadline) {
        await new Promise(resolve => setTimeout(resolve, 300));
        if (version !== modalVersion) return;
        const current = await update();
        if (current.captureEligible && (baseline.sampledAtMs == null || current.sampledAtMs > baseline.sampledAtMs)) {
          form.elements[button.dataset.point].value = current.rawAdcCounts;
          feedback(output, '已采集新读数。');
          return;
        }
      }
      if (version === modalVersion) feedback(output, '尚未收到有效新读数。可等待采样、调整采集间隔或手动填写。', 'warn');
    } catch (error) {
      if (version === modalVersion) feedback(output, actions.explain(error), 'error');
    } finally { button.disabled = false; }
  }));
  $('#soil-preview').addEventListener('click', async () => {
    try {
      const sample = await update();
      if (!sample.captureEligible || !form.elements.dryRaw.value || !form.elements.wetRaw.value) {
        feedback(output, '预览需要可用的原始读数及两个参考值。', 'warn');
        return;
      }
      const result = await api('/sensors/calibration', 'POST', { rawAdcCounts: sample.rawAdcCounts,
        dryRaw: Number(form.elements.dryRaw.value), wetRaw: Number(form.elements.wetRaw.value) });
      if (version === modalVersion) feedback(output, '土壤相对湿度 ' + Number(result.relativeMoisturePercent.toFixed(1)) +
        '% · ' + actions.reading(result.status));
    } catch (error) {
      if (version === modalVersion) feedback(output, actions.explain(error), 'error');
    }
  });
}

function pumpEditor(actions, data, pump) {
  showModal(actions, pump.id ? '编辑或标定水泵' : '添加水泵', '可输入量杯收集量和标定时长计算流量。模拟模式下，这些参数仅用于虚拟水泵。',
    input('name', '水泵名称', pump.name, 'required maxlength="85"') +
    `<label>水泵通道<select name="channel" required>${channels(data.capabilities.pumpChannels, pump.channel)}</select></label>` +
    '<div class="grid">' +
    input('collected', '标定收集量 (mL)', '', 'type="number" min=".01" step="any"') +
    input('calibration', '标定时长 (秒)', '', 'type="number" min=".001" step="any"') + '</div>' +
    '<button type="button" class="secondary" id="pump-preview">计算流量</button>' +
    input('flowMlPerMin', '标定流量 (mL/min)', pump.flowMlPerMin, 'type="number" min=".001" step="any"') +
    '<div class="grid">' +
    input('minDuration', '最短有效运行 (秒)', pump.minDurationMs == null ? '' : pump.minDurationMs / 1000,
      'type="number" min=".001" step=".001"') +
    input('maxDuration', '最长允许运行 (秒)', pump.maxDurationMs == null ? '' : pump.maxDurationMs / 1000,
      'type="number" min=".001" step=".001"') + '</div>',
    fields => write('/pumps', pump, {
      name: fields.get('name'), channel: value(fields.get('channel')), flowMlPerMin: value(fields.get('flowMlPerMin')),
      minDurationMs: fields.get('minDuration') ? Math.round(Number(fields.get('minDuration')) * 1000) : null,
      maxDurationMs: fields.get('maxDuration') ? Math.round(Number(fields.get('maxDuration')) * 1000) : null,
    }));
  const version = modalVersion;
  $('#pump-preview').addEventListener('click', async () => {
    try {
      const result = await api('/pumps/calibration', 'POST', {
        collectedVolumeMl: Number(form.elements.collected.value), durationMs: Number(form.elements.calibration.value) * 1000,
      });
      if (version !== modalVersion) return;
      form.elements.flowMlPerMin.value = result.flowMlPerMin;
      feedback($('.editor-feedback', modal), '已计算，保存后生效。');
    } catch (error) {
      if (version === modalVersion) feedback($('.editor-feedback', modal), actions.explain(error), 'error');
    }
  });
}

const autoModes = { off: '关闭', scheduled: '定时灌溉', smart: '智能灌溉' };
function zoneEditor(actions, data, zone) {
  const rule = zone.rule ?? {};
  const representatives = data.sensors.filter(sensor => data.plants.some(plant =>
    plant.enabled && plant.zoneId === zone.id && plant.soilSensorId === sensor.id));
  showModal(actions, zone.id ? '编辑分区和规则' : '添加分区',
    '先关联水泵和限额。智能模式的代表性探头须来自本分区已启用的植物。',
    input('name', '分区名称', zone.name, 'required maxlength="85"') +
    `<label>水泵<select name="pumpId" required>${rows(data.pumps, zone.pumpId, '选择水泵')}</select></label>` +
    choice('representativeSensorId', '代表性土壤探头', rows(representatives, zone.representativeSensorId)) +
    '<div class="grid">' + input('singleLimitMl', '单次上限 (mL)', rule.singleLimitMl, 'type="number" min="1"') +
    input('dailyLimitMl', '每日上限 (mL)', rule.dailyLimitMl, 'type="number" min="1"') + '</div>' +
    choice('autoMode', '自动灌溉模式', Object.entries(autoModes).map(([key, title]) =>
      option(key, title, rule.autoMode ?? 'off')).join('')) +
    '<section id="schedule-fields"><h3>每日定时</h3><div id="schedule-rows"></div>' +
    '<button type="button" class="secondary" id="add-schedule">添加时刻</button></section>' +
    '<section id="smart-fields"><h3>智能触发</h3><div class="grid">' +
    input('lowMoisturePercent', '低湿度阈值 (%)', rule.lowMoisturePercent, 'type="number" min="0" max="100" step="any"') +
    input('consecutiveLowReadings', '连续有效低湿度次数', rule.consecutiveLowReadings ?? 3, 'type="number" min="1" required') +
    input('smartDoseMl', '每次灌溉剂量 (mL)', rule.smartDoseMl, 'type="number" min="1"') +
    input('cooldown', '冷却时间 (秒)', rule.cooldownMs == null ? '' : rule.cooldownMs / 1000,
      'type="number" min=".001" step=".001"') + '</div></section>',
    values => write('/zones', zone, {
      name: values.get('name'), pumpId: Number(values.get('pumpId')),
      representativeSensorId: value(values.get('representativeSensorId')),
      rule: { autoMode: values.get('autoMode'), singleLimitMl: value(values.get('singleLimitMl')),
        dailyLimitMl: value(values.get('dailyLimitMl')), lowMoisturePercent: value(values.get('lowMoisturePercent')),
        consecutiveLowReadings: Number(values.get('consecutiveLowReadings') || 3), smartDoseMl: value(values.get('smartDoseMl')),
        cooldownMs: values.get('cooldown') ? Math.round(Number(values.get('cooldown')) * 1000) : null,
        schedule: [...form.querySelectorAll('.schedule-row')].filter(row => !row.closest('[hidden]') ||
          $('.schedule-time', row).value).map(row => ({ minuteOfDay: timeToMinute($('.schedule-time', row).value),
            targetVolumeMl: value($('.schedule-dose', row).value) })) },
    }));
  const add = (item = {}) => {
    const row = document.createElement('div');
    row.className = 'schedule-row';
    row.innerHTML = `<label>时间<input class="schedule-time" type="time" value="${item.minuteOfDay == null ? '' : minuteToText(item.minuteOfDay)}"></label>
      <label>剂量 (mL)<input class="schedule-dose" type="number" min="1" value="${escape(item.targetVolumeMl)}"></label>
      <button type="button" class="secondary">移除</button>`;
    $('button', row).onclick = () => row.remove();
    $('#schedule-rows').append(row);
    const required = form.elements.autoMode.value === 'scheduled';
    row.querySelectorAll('input').forEach(el => { el.required = required; });
  };
  (rule.schedule ?? []).forEach(add);
  $('#add-schedule').onclick = () => add();
  const adjust = () => {
    const mode = form.elements.autoMode.value;
    $('#schedule-fields').hidden = mode !== 'scheduled';
    $('#smart-fields').hidden = mode !== 'smart';
    $('#schedule-rows').querySelectorAll('input').forEach(el => { el.required = mode === 'scheduled'; });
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

const card = (name, summary, buttons) => `<article class="card"><h3>${escape(name)}</h3>
  <p class="description">${summary}</p><div class="actions">${buttons}</div></article>`;

function plantReading(plant, monitoring, readingName) {
  if (plant.soilSensorId == null) return '未绑定探头';
  const sample = monitoring.soil.find(row => row.sensorId === plant.soilSensorId);
  const moisture = sample?.relativeMoisturePercent;
  return readingName(sample?.status ?? 'missing') +
    (moisture == null ? '' : ' · ' + Number(moisture.toFixed(1)) + '%');
}

export function refreshPlantReadings(plants, monitoring, readingName) {
  for (const plant of plants) {
    const el = $(`[data-plant-reading="${plant.id}"]`);
    if (el) el.textContent = plantReading(plant, monitoring, readingName);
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
      let buttons = navButton('edit:' + item.id, kind === 'pumps' ? '编辑与标定' : '编辑');
      if (kind === 'plants') {
        const probe = data.sensors.find(entry => entry.id === item.soilSensorId);
        summary = `${item.enabled ? '已启用' : '已停用'} · ${escape(named(data.sensors, item.soilSensorId))} · ${escape(named(data.zones, item.zoneId))}
          <br>${probe?.dryRaw != null ? '已标定' : '未标定'} · <span data-plant-reading="${item.id}">${plantReading(item, data.monitoring, actions.reading)}</span>`;
        if (probe) buttons += navButton('sensor:' + probe.id, '标定');
        buttons += navButton('toggle:' + item.id, item.enabled ? '停用' : '启用');
      } else if (kind === 'sensors') {
        summary = `${item.channel == null ? '未绑定通道' : '通道 ' + item.channel} · ${item.dryRaw == null ? '未标定' : '已标定'}`;
        buttons += navButton('sensor:' + item.id, '标定');
      } else if (kind === 'zones') {
        const names = data.plants.filter(plant => plant.zoneId === item.id).map(plant => plant.name);
        summary = `${escape(named(data.pumps, item.pumpId))} · ${autoModes[item.autoMode]}
          <br>关联植物 ${escape(names.join('、') || '无')} · 代表探头 ${escape(named(data.sensors, item.representativeSensorId))}`;
      } else if (kind === 'groups') {
        summary = escape(item.zoneIds.map(id => named(data.zones, id)).join(' → '));
      } else {
        const zone = data.zones.find(z => z.pumpId === item.id);
        summary = `${item.channel == null ? '未绑定通道' : '通道 ' + item.channel} · ${escape(zone?.name ?? '无关联分区')}
          <br>流量 ${item.flowMlPerMin == null ? '未标定' : Number(item.flowMlPerMin.toFixed(2)) + ' mL/min'}
          · 时限 ${item.minDurationMs == null ? '—' : item.minDurationMs / 1000}–${item.maxDurationMs == null ? '—' : item.maxDurationMs / 1000} 秒`;
      }
      buttons += navButton('delete:' + item.id, '删除');
      return card(item.name, summary, buttons);
    }).join('') || '<p class="muted">暂无配置。</p>'}</div>`;
  holder.onclick = async event => {
    const button = event.target.closest('[data-edit]');
    if (!button) return;
    const [action, key] = button.dataset.edit.split(':');
    const id = Number(key);
    const item = entries.find(item => item.id === id);
    if (action === 'add' || action === 'edit') edit(actions, data, item ?? {});
    if (action === 'delete' && item) remove(actions, endpoint, item);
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
