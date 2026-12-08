import type { WaterStateResponse } from '../api/types';

export interface BitInfo {
  bit: number;
  label: string;
  hint?: string;
}

/** Биты поля `e` (StationErrorState в прошивке STM32, C:\stm32\Water). */
export const ERROR_BITS: BitInfo[] = [
  { bit: 0, label: 'Насос работает дольше 10 минут', hint: 'CRITICAL_PUMP_TIMEOUT' },
  { bit: 1, label: 'Датчик давления', hint: 'ERROR_PRESSURE_SENSOR (в прошивке не выставляется)' },
  { bit: 2, label: 'Ток насоса вне нормы', hint: 'CURRENT_PUMP: < 2.0 A или > 7.0 A' },
  { bit: 3, label: 'Ток полива вне нормы', hint: 'CURRENT_WATERING: < 2.5 A или > 8.0 A' },
  { bit: 4, label: 'Датчик тока', hint: 'ERROR_CURRENT_SENSOR (в прошивке не выставляется)' },
  { bit: 5, label: 'Залипание реле', hint: 'STICKING: ток > 1.5 A при выключенном реле' },
  { bit: 6, label: 'Резерв 6', hint: 'не используется' },
  { bit: 7, label: 'Резерв 7', hint: 'не используется' }
];

/** Биты поля `s` (aroundStatus в прошивке STM32). */
export const STATUS_BITS: BitInfo[] = [
  { bit: 0, label: 'Реле насоса замкнуто', hint: 'IsPumpActuallyOn' },
  { bit: 1, label: 'Реле полива замкнуто', hint: 'IsWateringActuallyOn' },
  { bit: 2, label: 'Насос запрошен', hint: 'IsPumpActive' },
  { bit: 3, label: 'Полив запрошен', hint: 'IsWateringActive' },
  { bit: 4, label: 'Приоритет полива', hint: 'IsWateringPriority' },
  { bit: 5, label: 'Кнопка удерживается', hint: 'BTN_EVENT_HOLD' }
];

export function hasBit(value: number, bit: number): boolean {
  return (value & (1 << bit)) !== 0;
}

export function activeBits(value: number, table: BitInfo[]): BitInfo[] {
  return table.filter(item => hasBit(value, item.bit));
}

export interface Alarm {
  level: 'error' | 'warn';
  source: 'water' | 'light' | 'server' | 'devices';
  text: string;
}

export function waterAlarms(state: WaterStateResponse | null): Alarm[] {
  if (!state) return [];
  const list: Alarm[] = [];
  const t = state.t;

  if (!state.link) {
    list.push({ level: 'error', source: 'water', text: 'нет связи espapi ↔ станция' });
  } else if (state.age > 10) {
    list.push({ level: 'warn', source: 'water', text: `нет телеметрии ${state.age} с` });
  }

  if (!t) {
    list.push({ level: 'warn', source: 'water', text: 'телеметрия ещё не получена' });
    return list;
  }

  if (!t.online) {
    list.push({ level: 'error', source: 'water', text: 'нет связи ESP ↔ STM32 (UART)' });
  }

  for (const item of activeBits(t.e, ERROR_BITS)) {
    const level = item.bit === 1 || item.bit === 4 ? 'warn' : 'error';
    list.push({ level, source: 'water', text: `ошибка станции: ${item.label.toLowerCase()}` });
  }

  if (t.have_settings && t.p < t.pon) {
    list.push({ level: 'warn', source: 'water', text: `давление ${t.p.toFixed(2)} бар ниже порога ${t.pon.toFixed(2)}` });
  }

  return list;
}

export function formatAge(seconds: number): string {
  if (seconds < 0) return '—';
  if (seconds < 60) return `${seconds} с`;
  if (seconds < 3600) return `${Math.floor(seconds / 60)} мин`;
  if (seconds < 86400) return `${Math.floor(seconds / 3600)} ч`;
  return `${Math.floor(seconds / 86400)} д`;
}

export function formatUptime(seconds: number): string {
  const d = Math.floor(seconds / 86400);
  const h = Math.floor((seconds % 86400) / 3600);
  const m = Math.floor((seconds % 3600) / 60);
  if (d) return `${d} д ${h} ч`;
  if (h) return `${h} ч ${m} мин`;
  return `${m} мин`;
}

export function clock(ts: number): string {
  return new Date(ts * 1000).toLocaleTimeString('ru-RU', { hour: '2-digit', minute: '2-digit' });
}

export function clockFull(ts: number): string {
  return new Date(ts * 1000).toLocaleString('ru-RU', {
    day: '2-digit', month: '2-digit', hour: '2-digit', minute: '2-digit'
  });
}
