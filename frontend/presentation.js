export function soilMoisture(value) {
  return Number.isFinite(value) ? `${Number(value.toFixed(1))}%` : '—';
}

export function minuteToText(minute) {
  return String(Math.floor(minute / 60)).padStart(2, '0') + ':' + String(minute % 60).padStart(2, '0');
}

export const weekdayNames = ['一', '二', '三', '四', '五', '六', '日'];
export const repeatNames = { daily: '每天', once: '仅执行一次', weekly: '每周', interval: '每隔 N 天' };

export function scheduleText(entry) {
  let repeat = '每天';
  if (entry.repeat === 'weekly') repeat = '每周' + weekdayNames.filter((_, i) => entry.weekdays & (1 << i)).join('、');
  if (entry.repeat === 'interval') repeat = `每隔${entry.intervalDays}天`;
  if (entry.repeat === 'once') {
    const [, month, day] = (entry.startDate ?? '').split('-');
    repeat = `仅${Number(month)}月${Number(day)}日`;
  }
  return `${repeat}${minuteToText(entry.minuteOfDay)} · ${entry.targetVolumeMl ?? '—'} mL`;
}

export function localStamp(utc, offsetMinutes, includeSeconds = false) {
  return new Date((utc + offsetMinutes * 60) * 1000).toISOString()
    .slice(0, includeSeconds ? 19 : 16).replace('T', ' ');
}

export function nextPlanText(runtime, showVolume = true) {
  const plan = runtime?.nextPlan;
  return plan ? localStamp(plan.utcSeconds, runtime.utcOffsetMinutes) + (showVolume ? ` · ${plan.targetVolumeMl} mL` : '') +
    (plan.withinWindow ? '' : ' · 超出允许时段') : '';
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
