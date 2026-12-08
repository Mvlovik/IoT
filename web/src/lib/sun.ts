export interface SunTimes {
  sunrise: number;
  sunset: number;
  polar: 'day' | 'night' | null;
}

/** Восход/закат в минутах от локальной полуночи (алгоритм NOAA, упрощённый). */
export function sunTimes(date: Date, lat: number, lon: number): SunTimes {
  const rad = Math.PI / 180;
  const start = new Date(date.getFullYear(), 0, 0);
  const day = Math.floor((date.getTime() - start.getTime()) / 86400000);
  const gamma = (2 * Math.PI / 365) * (day - 1 + 0.5);

  const eqtime = 229.18 * (
    0.000075 +
    0.001868 * Math.cos(gamma) -
    0.032077 * Math.sin(gamma) -
    0.014615 * Math.cos(2 * gamma) -
    0.040849 * Math.sin(2 * gamma)
  );
  const decl =
    0.006918 -
    0.399912 * Math.cos(gamma) +
    0.070257 * Math.sin(gamma) -
    0.006758 * Math.cos(2 * gamma) +
    0.000907 * Math.sin(2 * gamma) -
    0.002697 * Math.cos(3 * gamma) +
    0.00148 * Math.sin(3 * gamma);

  const latRad = lat * rad;
  const cosHa = Math.cos(90.833 * rad) / (Math.cos(latRad) * Math.cos(decl)) -
                Math.tan(latRad) * Math.tan(decl);

  if (cosHa > 1) return { sunrise: 0, sunset: 0, polar: 'night' };
  if (cosHa < -1) return { sunrise: 0, sunset: 1440, polar: 'day' };

  const ha = Math.acos(cosHa) / rad;
  const tz = -date.getTimezoneOffset();
  const norm = (value: number) => ((value + tz) % 1440 + 1440) % 1440;

  return {
    sunrise: norm(720 - 4 * (lon + ha) - eqtime),
    sunset: norm(720 - 4 * (lon - ha) - eqtime),
    polar: null
  };
}

export function minutesNow(date: Date = new Date()): number {
  return date.getHours() * 60 + date.getMinutes();
}

export function hhmmToMinutes(value: string): number {
  const [h, m] = value.split(':').map(Number);
  return (h || 0) * 60 + (m || 0);
}

export function formatMinutes(value: number): string {
  const total = Math.round(value) % 1440;
  const h = Math.floor(total / 60);
  const m = total % 60;
  return `${String(h).padStart(2, '0')}:${String(m).padStart(2, '0')}`;
}

/** Интервал в минутах, корректно разбитый на части при переходе через полночь. */
export function intervalBlocks(on: string, off: string): Array<[number, number]> {
  const start = hhmmToMinutes(on);
  const end = hhmmToMinutes(off);
  if (start === end) return [];
  if (start < end) return [[start, end]];
  return [[start, 1440], [0, end]];
}
