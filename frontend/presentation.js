export function soilMoisture(value) {
  return Number.isFinite(value) ? `${Number(value.toFixed(1))}%` : '—';
}

export function minuteToText(minute) {
  return String(Math.floor(minute / 60)).padStart(2, '0') + ':' + String(minute % 60).padStart(2, '0');
}

export function remainingTime(seconds) {
  const rounded = Math.ceil(seconds);
  const hours = Math.floor(rounded / 3600);
  const minutes = Math.floor(rounded / 60);
  return hours ? `${hours} 小时 ${minutes % 60} 分钟` :
    minutes ? `${minutes} 分钟 ${rounded % 60} 秒` : `${rounded} 秒`;
}

const automaticNames = {
  unavailable: '自动执行不可用', paused: '全局自动已暂停', fault: '故障锁定', time_unknown: '等待可信时间',
  outside_window: '当前不在允许时段', incomplete: '配置未就绪', cooling: '冷却中',
  waiting_sample: '等待有效的新采样', wet: '湿度达到阈值', counting: '正在累计连续低湿采样',
  queued: '已达到触发条件，等待设备调度', quota: '可用额度不足', schedule: '等待定时时刻',
  executing: '正在处理本分区的自动灌溉', date_protected: '定时受日期保护限制',
};

export function automaticStateText(runtime, irrigation) {
  if (!runtime) return '当前自动状态待同步';
  if (runtime.state === 'busy') {
    const queued = runtime.candidate ? '已排队，' : '';
    if (irrigation?.phase === 'idle') {
      if (!irrigation.stateReliable) return queued + '等待运行状态保存';
      if (!irrigation.group) return queued + '等待设备调度';
    }
    return queued + '等待当前执行或结算';
  }
  return automaticNames[runtime.state] ?? '等待设备状态';
}
