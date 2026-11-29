import { api } from './api.js';

export async function renderSimulation(page, device, saveForm, stillCurrent) {
  const $ = selector => page.querySelector(selector);
  const inputs = await api('/simulation/sensors');
  if (!stillCurrent()) return;
    addSimulatorForm(page, inputs, saveForm);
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

function addSimulatorForm(page, input, saveForm) {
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
  const form = page.querySelector('#simulation-form');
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
