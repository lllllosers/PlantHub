import { api } from './api.js';

const form = document.querySelector('#provision-form');
const output = document.querySelector('#provision-feedback');
const scanButton = document.querySelector('#scan');
const scanStatus = document.querySelector('#scan-status');
const networks = document.querySelector('#networks');
const { ssid, password } = form.elements;
const visibility = document.querySelector('#show-password');
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));
const scanRetryHint = '可重新扫描或手动输入名称。';
const scanFailures = {
  station_busy: '设备仍在连接家庭 Wi-Fi。',
  station_enable_failed: '设备无法启用扫描所需的 Wi-Fi 模式。',
  scan_start_failed: '设备无法启动 Wi-Fi 扫描。',
  scan_event_failed: '设备报告 Wi-Fi 扫描失败。',
  scan_timeout: '设备扫描超时。',
  scan_result_count_failed: '设备无法读取扫描结果。',
  scan_results_failed: '设备无法读取扫描结果。',
  scan_cleanup_pending: '设备仍在清理上次扫描。',
  scan_unavailable: '当前配网窗口暂不能扫描。',
  provisioning_only: '配网窗口已不可用。请确认仍连接设备热点。',
};

function transientScanError(error) {
  return !error.status || [408, 429].includes(error.status) || error.status >= 500;
}

function selectNetwork(button, network) {
  for (const choice of networks.children) choice.setAttribute('aria-pressed', String(choice === button));
  if (ssid.value !== network.ssid || !network.encrypted) password.value = '';
  ssid.value = network.ssid;
  ssid.readOnly = true;
  password.required = network.encrypted;
  password.focus();
}

document.querySelector('#manual').addEventListener('click', () => {
  for (const choice of networks.children) choice.setAttribute('aria-pressed', 'false');
  ssid.readOnly = false;
  password.required = false;
  ssid.focus();
});

visibility.addEventListener('click', () => {
  const show = password.type === 'password';
  password.type = show ? 'text' : 'password';
  visibility.textContent = show ? '隐藏密码' : '显示密码';
  visibility.setAttribute('aria-pressed', String(show));
});

async function scan() {
  if (scanButton.disabled) return;
  scanButton.disabled = true;
  scanStatus.textContent = '正在扫描附近网络…';
  networks.replaceChildren();
  try {
    // 受理回包也可能丢失。继续查询当前状态，由用户决定是否再次发起扫描。
    await api('/network/scan', 'POST', {}).catch(error => {
      if (!transientScanError(error)) throw error;
    });
    const deadline = performance.now() + 34_000;
    let interval = 700;
    let unreachable = false;
    while (performance.now() < deadline) {
      await sleep(Math.min(interval, deadline - performance.now()));
      if (performance.now() >= deadline) break;
      let result;
      try {
        result = await api('/network/scan');
      } catch (error) {
        if (!transientScanError(error)) throw error;
        unreachable = true;
        interval = Math.min(interval * 2, 2800);
        scanStatus.textContent = '正在尝试恢复与设备热点的连接…';
        continue;
      }
      unreachable = false;
      interval = 700;
      scanStatus.textContent = '正在扫描附近网络…';
      if (result.state === 'scanning') continue;
      if (result.state !== 'ready') {
        const message = result.state === 'failed'
          ? scanFailures[result.reason] ?? '设备扫描失败。'
          : '设备未开始扫描。';
        scanStatus.textContent = message + scanRetryHint;
        return;
      }
      for (const network of result.networks) {
        const button = document.createElement('button');
        button.type = 'button';
        button.className = 'secondary';
        const name = document.createElement('span');
        name.textContent = network.ssid;
        const details = document.createElement('small');
        details.textContent = `${network.rssi} dBm · ${network.encrypted ? '加密' : '开放'}`;
        button.append(name, details);
        button.setAttribute('aria-pressed', String(ssid.readOnly && ssid.value === network.ssid));
        button.addEventListener('click', () => selectNetwork(button, network));
        networks.append(button);
      }
      scanStatus.textContent = networks.children.length ? '请选择网络。' : '未找到可用网络，可重新扫描或手动输入名称。';
      return;
    }
    scanStatus.textContent = (unreachable ? '暂时无法连接设备热点。' : '等待扫描结果超时。') + scanRetryHint;
  } catch (error) {
    scanStatus.textContent = (scanFailures[error.message] ?? '无法读取设备扫描状态。') + scanRetryHint;
  } finally {
    scanButton.disabled = false;
  }
}

async function checkConnection() {
  const deadline = Date.now() + 26_000;
  do {
    await sleep(1200);
    const status = await api('/network/status').catch(() => null);
    if (!status?.lastSaveResult) continue;
    if (status.lastSaveResult !== 'applied' || ['connect_rejected', 'address_timeout', 'lifecycle_fault'].includes(status.stationIssue)) {
      return '未能连接家庭 Wi-Fi。请检查名称与密码后重试，或查看串口状态。';
    }
    if (status.stationIp) return `已连接家庭 Wi-Fi。切换到家庭网络后打开 http://${status.stationIp}/。`;
  } while (Date.now() < deadline);
  return '临时热点可能已关闭。请从串口状态确认是否已连接及设备地址。';
}

scanButton.addEventListener('click', scan);
scan();

form.addEventListener('submit', async event => {
  event.preventDefault();
  const button = form.querySelector('[type="submit"]');
  output.hidden = false;
  if (!ssid.value) {
    output.dataset.tone = 'error';
    output.textContent = '请选择 Wi-Fi 或手动输入名称。';
    return;
  }
  button.disabled = true;
  const fields = new FormData(form);
  output.dataset.tone = 'neutral';
  output.textContent = '正在提交配网请求…';
  try {
    await api('/network/provision', 'POST', Object.fromEntries(fields));
    password.value = '';
    output.textContent = '设备正在尝试连接家庭 Wi-Fi…';
    output.textContent = await checkConnection();
  } catch (error) {
    output.dataset.tone = 'error';
    output.textContent = {
      invalid_credentials: '请检查 Wi-Fi 名称与密码长度。',
      invalid_setup_code: '配网码错误或已失效，请核对串口。',
      action_unavailable: '设备暂时无法更改网络，请查看串口状态。',
      connection_lost: '与设备热点的连接已断开，请从串口确认是否已连接家庭 Wi-Fi。',
    }[error.message] ?? '配网请求未能确认，请查看串口。';
  } finally {
    button.disabled = false;
  }
});
