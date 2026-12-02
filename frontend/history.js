import { api } from './api.js';
import { localStamp } from './presentation.js';

const metrics = {
  soil: ['土壤相对湿度', '%', [0, 100]],
  temperature: ['空气温度', '°C'],
  humidity: ['空气相对湿度', '%', [0, 100]],
  vpd: ['饱和水汽压差 (VPD)', 'kPa'],
};
const colors = ['#247341', '#356ca0'];
const wait = ms => new Promise(resolve => setTimeout(resolve, ms));

async function loadSeries(query, current) {
  const deadline = performance.now() + 35000;
  while (current() && performance.now() < deadline) {
    const result = await api('/history/monitoring?' + query);
    if (result.state !== 'reading') return result;
    await wait(400);
  }
  if (current()) throw new Error('history_read_failed');
}

export function mountMonitoringHistory(section, onPage, offset) {
  section.innerHTML = `<section class="card"><h2>环境监测</h2>
    <div class="history-controls">
      <label>指标<select name="metric">${Object.entries(metrics).map(([key, [name]]) =>
        `<option value="${key}">${name}</option>`).join('')}</select></label>
      <label>时间范围<select name="hours"><option value="24">最近 24 小时</option>
        <option value="168">最近 7 天</option><option value="336">最近 14 天</option></select></label>
      <label>植物或探头<select name="sensor"></select></label>
      <label>对比植物或探头<select name="compare"></select></label>
      <button type="button" class="secondary">刷新曲线</button>
    </div>
    <p class="description history-note" role="status"></p>
    <div class="history-plot" hidden>
      <ul class="history-legend" aria-label="曲线图例"></ul>
      <canvas tabindex="0" aria-label="历史曲线，使用方向键查看采样值"></canvas>
      <p class="description history-point" aria-live="polite">点击曲线或使用方向键查看采样时间与数值。</p>
    </div></section>`;
  const field = name => section.querySelector(`[name="${name}"]`);
  const [metric, hours, sensor, compare] = ['metric', 'hours', 'sensor', 'compare'].map(field);
  const plot = section.querySelector('.history-plot');
  const note = section.querySelector('.history-note');
  const canvas = plot.querySelector('canvas');
  const pointLabel = plot.querySelector('.history-point');
  const legend = plot.querySelector('ul');
  let revision = 0, probes, plotCleanup;
  let resize;

  async function loadProbes() {
    const [sensors, plants] = await Promise.all([api('/sensors'), api('/plants')]);
    if (!onPage()) return;
    probes = sensors;
    for (const select of [sensor, compare]) {
      select.replaceChildren(new Option(select === compare ? '无对比' : '选择植物或探头', ''));
      for (const probe of probes) {
        const plant = plants.find(item => item.soilSensorId === probe.id);
        select.add(new Option(plant ? `${plant.name} · ${probe.name}` : probe.name, probe.id));
      }
    }
    if (probes.length) sensor.selectedIndex = 1;
  }

  async function refresh() {
    const request = ++revision;
    const current = () => onPage() && request === revision;
    const soil = metric.value === 'soil';
    const selectedMetric = metric.value;
    sensor.closest('label').hidden = compare.closest('label').hidden = !soil;
    plotCleanup?.();
    resize?.disconnect();
    plot.hidden = true;
    note.textContent = '正在读取历史采样…';
    try {
      if (soil && !probes) await loadProbes();
      if (!current()) return;
      for (const option of compare.options) option.disabled = option.value !== '' && option.value === sensor.value;
      if (compare.value === sensor.value) compare.value = '';
      const choices = soil ? [sensor, compare].filter(select => select.value) : [null];
      if (!choices.length) {
        note.textContent = '请先配置并选择土壤探头。';
        return;
      }
      const series = [];
      for (const select of choices) {
        const query = `hours=${hours.value}&metric=${selectedMetric}` + (select ? `&sensorId=${select.value}` : '');
        const name = select?.selectedOptions[0].textContent ?? metrics[selectedMetric][0];
        const loaded = await loadSeries(query, current);
        if (!current()) return;
        series.push({ ...loaded, name });
      }
      const valid = series.some(item => item.points.some(([, value]) => value != null));
      const limited = series.some(item => item.limited);
      note.textContent = [valid ? '' : '所选范围内暂无有效采样。',
        limited ? '高频采样文件已按设备读取上限截取。' : ''].filter(Boolean).join(' ');
      if (!valid) return;

      legend.replaceChildren(...series.map((item, i) => {
        const li = document.createElement('li');
        li.dataset.series = i;
        const count = item.points.filter(([, value]) => value != null).length;
        li.textContent = item.name + (count ? '' : '（暂无有效采样）');
        return li;
      }));
      pointLabel.textContent = '点击曲线或使用方向键查看采样时间与数值。';
      plot.hidden = false;
      const chart = plotHistory(canvas, series, metrics[selectedMetric], offset(), pointLabel);
      const observer = new ResizeObserver(() => {
        if (current()) chart.draw();
        else observer.disconnect();
      });
      resize = observer;
      observer.observe(canvas);
      plotCleanup = chart.detach;
      chart.draw();
    } catch (error) {
      if (current()) note.textContent = error.message === 'history_time_unknown' ?
        '设备尚无可信时间，暂时无法按日期查询。' : '暂时无法读取历史采样，请刷新重试。';
    }
  }
  section.addEventListener('change', refresh);
  section.querySelector('button').onclick = refresh;
  refresh();
}

function plotHistory(canvas, series, [, unit, scale], offset, label) {
  const ctx = canvas.getContext('2d');
  const start = Math.min(...series.map(item => item.startUtc));
  const end = Math.max(...series.map(item => item.endUtc));
  const valid = series.flatMap((item, i) => item.points.filter(([, value]) => value != null)
    .map(([utc, value]) => ({ utc, value, i }))).sort((a, b) => a.utc - b.utc);
  const values = valid.map(point => point.value);
  const minimum = Math.min(...values);
  const maximum = Math.max(...values);
  const pad = Math.max((maximum - minimum) / 10, unit === 'kPa' ? 0.05 : 1);
  const [low, high] = scale ?? [unit === 'kPa' ? Math.max(0, minimum - pad) : minimum - pad, maximum + pad];
  let selected = -1, width, height;
  const left = 40, right = 10, top = 18, bottom = 28;
  const x = utc => left + (utc - start) / (end - start) * (width - left - right);
  const y = value => height - bottom - (value - low) / (high - low) * (height - top - bottom);
  const format = value => String(Number(value.toFixed(unit === 'kPa' ? 2 : 1)));
  const draw = () => {
    width = Math.round(canvas.clientWidth);
    height = Math.round(canvas.clientHeight);
    if (!width || !height) return;
    const ratio = Math.min(2, window.devicePixelRatio || 1);
    canvas.width = width * ratio;
    canvas.height = height * ratio;
    ctx.scale(ratio, ratio);
    ctx.font = '11px system-ui';
    ctx.fillStyle = '#52675a';
    ctx.strokeStyle = '#dce8dd';
    ctx.textAlign = 'right';
    for (let tick = 0; tick <= 4; ++tick) {
      const value = low + (high - low) * tick / 4;
      const row = y(value);
      ctx.fillText(format(value), left - 6, row + 4);
      ctx.beginPath();
      ctx.moveTo(left, row);
      ctx.lineTo(width - right, row);
      ctx.stroke();
    }
    const ticks = width < 440 ? 2 : 4;
    for (let tick = 0; tick <= ticks; ++tick) {
      const utc = start + (end - start) * tick / ticks;
      ctx.textAlign = tick === 0 ? 'left' : tick === ticks ? 'right' : 'center';
      const stamp = localStamp(utc, offset);
      ctx.fillText(end - start <= 86500 ? stamp.slice(5) : stamp.slice(5, 10), x(utc), height - 6);
    }
    ctx.textAlign = 'left';
    ctx.fillText(unit, 2, 11);
    series.forEach(({ points }, i) => {
      ctx.strokeStyle = ctx.fillStyle = colors[i];
      ctx.lineWidth = 1.75;
      ctx.beginPath();
      let previous = false;
      for (const [utc, value, gap] of points) {
        if (value == null) {
          previous = false;
          continue;
        }
        if (previous && !gap) ctx.lineTo(x(utc), y(value));
        else ctx.moveTo(x(utc), y(value));
        previous = true;
      }
      ctx.stroke();
      for (const [utc, value] of points) {
        if (value == null) continue;
        ctx.beginPath();
        ctx.arc(x(utc), y(value), 1.8, 0, 2 * Math.PI);
        ctx.fill();
      }
    });
    if (selected >= 0) {
      const point = valid[selected];
      ctx.fillStyle = colors[point.i];
      ctx.beginPath();
      ctx.arc(x(point.utc), y(point.value), 5, 0, 2 * Math.PI);
      ctx.fill();
    }
  };
  const select = index => {
    selected = index;
    const point = valid[index];
    label.textContent = `${series[point.i].name} · ${localStamp(point.utc, offset, true)} · ${format(point.value)} ${unit}`;
    draw();
  };
  const click = event => {
    const bounds = canvas.getBoundingClientRect();
    const distance = point => Math.hypot(x(point.utc) - (event.clientX - bounds.left),
      y(point.value) - (event.clientY - bounds.top));
    select(valid.reduce((nearest, point, index) => distance(point) < distance(valid[nearest]) ? index : nearest, 0));
  };
  const key = event => {
    if (event.key !== 'ArrowLeft' && event.key !== 'ArrowRight') return;
    event.preventDefault();
    select(Math.max(0, Math.min(valid.length - 1, selected + (event.key === 'ArrowRight' ? 1 : -1))));
  };
  canvas.addEventListener('click', click);
  canvas.addEventListener('keydown', key);
  return { draw, detach: () => {
    canvas.removeEventListener('click', click);
    canvas.removeEventListener('keydown', key);
  } };
}
