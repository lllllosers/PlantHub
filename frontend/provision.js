import { api } from './api.js';

const form = document.querySelector('#provision-form');
const output = document.querySelector('#provision-feedback');
const scanButton = document.querySelector('#scan');
const scanStatus = document.querySelector('#scan-status');
const networks = document.querySelector('#networks');
const { ssid, password } = form.elements;
const visibility = document.querySelector('#show-password');
const sleep = ms => new Promise(resolve => setTimeout(resolve, ms));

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
  scanButton.disabled = true;
  scanStatus.textContent = '正在扫描附近网络…';
  networks.replaceChildren();
  try {
    await api('/network/scan', 'POST', {});
    const deadline = Date.now() + 32_000;
    do {
      await sleep(700);
      const result = await api('/network/scan');
      if (result.state === 'scanning') continue;
      if (result.state !== 'ready') break;
      for (const network of result.networks) {
        const button = document.createElement('button');
        button.type = 'button';
        button.className = 'secondary';
        button.textContent = `${network.ssid} · ${network.rssi} dBm · ${network.encrypted ? '加密' : '开放'}`;
        button.setAttribute('aria-pressed', String(ssid.readOnly && ssid.value === network.ssid));
        button.addEventListener('click', () => selectNetwork(button, network));
        networks.append(button);
      }
      scanStatus.textContent = networks.children.length ? '请选择网络。' : '未找到可用网络，可重新扫描或手动输入名称。';
      return;
    } while (Date.now() < deadline);
  } catch {
    // 共享无线射频期间临时热点可能短暂无法响应，保留手动入口。
  } finally {
    scanButton.disabled = false;
  }
  scanStatus.textContent = '扫描未完成，可重新扫描或手动输入名称。';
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
