import { api } from './api.js';

const form = document.querySelector('#provision-form');
const output = document.querySelector('#provision-feedback');
form.addEventListener('submit', async event => {
  event.preventDefault();
  const button = form.querySelector('button');
  button.disabled = true;
  const fields = new FormData(form);
  output.hidden = false;
  output.dataset.tone = 'neutral';
  output.textContent = '正在提交配网请求…';
  try {
    await api('/network/provision', 'POST', Object.fromEntries(fields));
    form.reset();
    output.textContent = '请求已受理。连接可能中断，请从串口状态确认结果和设备地址。';
  } catch (error) {
    output.dataset.tone = 'error';
    output.textContent = {
      invalid_credentials: '请检查 Wi-Fi 名称与密码长度。',
      invalid_setup_code: '配网码错误或已失效，请核对串口。',
      action_unavailable: '当前无法配网，请检查串口状态。',
      connection_lost: '连接中断，无法确认是否受理。请先查看串口状态。',
    }[error.message] ?? '配网请求未能确认，请查看串口。';
    button.disabled = false;
  }
});
