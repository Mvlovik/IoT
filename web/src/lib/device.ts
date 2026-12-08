import { readCookie, writeCookie } from './cookies';

const KEY = 'iot.device';
const COOKIE = 'iot_device';
const MAX_AGE = 365 * 24 * 3600;

function randomId(): string {
  const c = globalThis.crypto as Crypto & { randomUUID?: () => string };
  if (typeof c.randomUUID === 'function') return c.randomUUID();
  const bytes = new Uint8Array(16);
  c.getRandomValues(bytes);
  return Array.from(bytes, byte => byte.toString(16).padStart(2, '0')).join('');
}

let cached = '';

/**
 * Стабильный идентификатор этого браузера. Ключи, созданные в веб-интерфейсе,
 * привязываются к нему: вход тем же ключом из другого браузера/устройства
 * блокирует ключ. Cookie — резерв, если браузер почистил localStorage.
 */
export function deviceId(): string {
  if (cached) return cached;
  try {
    let id = localStorage.getItem(KEY);
    if (!id) {
      id = readCookie(COOKIE);
      if (id) localStorage.setItem(KEY, id);
    }
    if (!id) {
      id = randomId();
      localStorage.setItem(KEY, id);
    }
    writeCookie(COOKIE, id, MAX_AGE);
    cached = id;
    return id;
  } catch {
    cached = readCookie(COOKIE) || randomId();
    return cached;
  }
}
