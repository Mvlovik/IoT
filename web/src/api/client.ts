import { deviceId } from '../lib/device';
import type {
  BatteryResponse, ConfigResult, CreateTokenResponse, DevicesResponse,
  HealthResponse, Identity, LightResponse, RelayStateResponse, RelaysResponse,
  RequestsResponse, SettingsResponse, TokenInfo, TokensResponse,
  WaterHistoryResponse, WaterLog, WaterStateResponse, WaterUsageResponse
} from './types';

let token = '';
let unauthorizedHandler: (() => void) | null = null;

export function setToken(value: string): void {
  token = value;
}

export function setUnauthorizedHandler(fn: (() => void) | null): void {
  unauthorizedHandler = fn;
}

export class ApiError extends Error {
  status: number;

  constructor(message: string, status: number) {
    super(message);
    this.status = status;
  }
}

function headers(extra?: HeadersInit): Headers {
  const h = new Headers(extra);
  if (token) h.set('X-Api-Key', token);
  h.set('X-Device-Id', deviceId());
  return h;
}

async function parse<T>(response: Response): Promise<T> {
  const text = await response.text();
  let data: unknown = null;
  try {
    data = text ? JSON.parse(text) : null;
  } catch {
    data = null;
  }

  if (!response.ok) {
    if (response.status === 401) {
      unauthorizedHandler?.();
    }
    const message = (data as { error?: string } | null)?.error ?? `HTTP ${response.status}`;
    throw new ApiError(message, response.status);
  }

  return data as T;
}

async function request<T>(path: string, init: RequestInit = {}): Promise<T> {
  const response = await fetch(`/api/v1${path}`, {
    ...init,
    headers: headers(init.headers),
    cache: 'no-store'
  });
  return parse<T>(response);
}

interface RelayRuleInput {
  days: string;
  on?: string;
  off?: string;
  on_mode?: 'time' | 'sun';
  on_anchor?: 'sunrise' | 'sunset';
  on_offset?: number;
  off_mode?: 'time' | 'sun';
  off_anchor?: 'sunrise' | 'sunset';
  off_offset?: number;
}

function relayRuleQuery(id: string, ch: number, rule: RelayRuleInput): URLSearchParams {
  return new URLSearchParams({
    id,
    ch: String(ch),
    days: rule.days,
    on: rule.on ?? '00:00',
    off: rule.off ?? '00:00',
    on_mode: rule.on_mode ?? 'time',
    on_anchor: rule.on_anchor ?? 'sunrise',
    on_offset: String(rule.on_offset ?? 0),
    off_mode: rule.off_mode ?? 'time',
    off_anchor: rule.off_anchor ?? 'sunrise',
    off_offset: String(rule.off_offset ?? 0)
  });
}

export const api = {
  whoami(): Promise<Identity> {
    return request<Identity>('/whoami');
  },

  async getConfig(): Promise<ConfigResult> {
    const response = await fetch('/api/v1/config', {
      headers: headers(),
      cache: 'no-store'
    });
    if (!response.ok) {
      await parse<unknown>(response);
    }
    return {
      text: await response.text(),
      etag: (response.headers.get('ETag') ?? '').replace(/"/g, '')
    };
  },

  putConfig(body: string, etag: string): Promise<{ rev: string }> {
    const extra: Record<string, string> = { 'Content-Type': 'application/json' };
    if (etag) extra['If-Match'] = `"${etag}"`;
    return request<{ rev: string }>('/config', { method: 'PUT', headers: extra, body });
  },

  getLight(): Promise<LightResponse> {
    return request<LightResponse>('/light');
  },

  setLightChannel(ch: 2 | 3, value: number): Promise<unknown> {
    return request(`/light?ch=${ch}&value=${value}`, { method: 'POST' });
  },

  setLightMode(mode: 'off' | 'evening' | 'max' | 'night'): Promise<unknown> {
    return request(`/light?mode=${mode}`, { method: 'POST' });
  },

  getDevices(): Promise<DevicesResponse> {
    return request<DevicesResponse>('/devices');
  },

  wakeDevice(mac: string): Promise<{ ok: boolean; mac: string }> {
    return request<{ ok: boolean; mac: string }>(
      `/devices/wake?mac=${encodeURIComponent(mac)}`,
      { method: 'POST' }
    );
  },

  getBattery(): Promise<BatteryResponse> {
    return request<BatteryResponse>('/telemetry/battery');
  },

  getTokens(): Promise<TokensResponse> {
    return request<TokensResponse>('/tokens');
  },

  createToken(name: string, perms: string, options: { ttl?: number; bind?: boolean } = {}): Promise<CreateTokenResponse> {
    const params = new URLSearchParams({ name, perms });
    if (options.ttl && options.ttl > 0) params.set('ttl', String(options.ttl));
    if (options.bind) params.set('bind', '1');
    return request<CreateTokenResponse>(`/tokens?${params.toString()}`, { method: 'POST' });
  },

  setTokenPerms(name: string, perms: string): Promise<{ ok: boolean }> {
    const query = `?name=${encodeURIComponent(name)}&perms=${encodeURIComponent(perms)}`;
    return request<{ ok: boolean }>(`/tokens${query}`, { method: 'PATCH' });
  },

  bindToken(name: string): Promise<{ ok: boolean; device: string }> {
    const query = `?name=${encodeURIComponent(name)}&bind=1`;
    return request<{ ok: boolean; device: string }>(`/tokens${query}`, { method: 'PATCH' });
  },

  unblockToken(name: string): Promise<{ ok: boolean; blocked: boolean }> {
    const query = `?name=${encodeURIComponent(name)}&unblock=1`;
    return request<{ ok: boolean; blocked: boolean }>(`/tokens${query}`, { method: 'PATCH' });
  },

  deleteToken(name: string): Promise<{ ok: boolean }> {
    return request<{ ok: boolean }>(`/tokens?name=${encodeURIComponent(name)}`, { method: 'DELETE' });
  },

  getRequests(limit: number): Promise<RequestsResponse> {
    return request<RequestsResponse>(`/esp32/requests?limit=${limit}`);
  },

  async fetchRequests(limit: number): Promise<RequestsResponse> {
    return request<RequestsResponse>(`/esp32/requests?limit=${limit}`);
  },

  getHealth(): Promise<HealthResponse> {
    return request<HealthResponse>('/health');
  },

  getWaterState(): Promise<WaterStateResponse> {
    return request<WaterStateResponse>('/water/state');
  },

  getWaterHistory(range: '5m' | '1h' | '24h' | '7d'): Promise<WaterHistoryResponse> {
    return request<WaterHistoryResponse>(`/water/history?range=${range}`);
  },

  getWaterLogs(limit = 30): Promise<{ ok: boolean; logs: WaterLog[] }> {
    return request<{ ok: boolean; logs: WaterLog[] }>(`/water/logs?limit=${limit}`);
  },

  getRelays(): Promise<RelaysResponse> {
    return request<RelaysResponse>('/relays');
  },

  createRelay(name: string, host: string, port: number, channels: number): Promise<{ ok: boolean; id: string }> {
    const query = new URLSearchParams({
      name, host, port: String(port), channels: String(channels)
    });
    return request<{ ok: boolean; id: string }>(`/relays?${query.toString()}`, { method: 'POST' });
  },

  updateRelay(id: string, patch: { name?: string; host?: string; port?: number; channels?: number }): Promise<{ ok: boolean }> {
    const query = new URLSearchParams({ id });
    if (patch.name) query.set('name', patch.name);
    if (patch.host) query.set('host', patch.host);
    if (patch.port) query.set('port', String(patch.port));
    if (patch.channels) query.set('channels', String(patch.channels));
    return request<{ ok: boolean }>(`/relays?${query.toString()}`, { method: 'PATCH' });
  },

  deleteRelay(id: string): Promise<{ ok: boolean }> {
    return request<{ ok: boolean }>(`/relays?id=${encodeURIComponent(id)}`, { method: 'DELETE' });
  },

  getRelayState(id: string): Promise<RelayStateResponse> {
    return request<RelayStateResponse>(`/relay/state?id=${encodeURIComponent(id)}`);
  },

  setRelay(id: string, ch: number, on: boolean): Promise<RelayStateResponse> {
    const query = new URLSearchParams({ id, ch: String(ch), on: on ? '1' : '0' });
    return request<RelayStateResponse>(`/relay/set?${query.toString()}`, { method: 'POST' });
  },

  addRelayRule(id: string, ch: number, rule: RelayRuleInput): Promise<{ ok: boolean }> {
    const query = relayRuleQuery(id, ch, rule);
    return request<{ ok: boolean }>(`/relay/schedule?${query.toString()}`, { method: 'POST' });
  },

  deleteRelayRule(id: string, ch: number, index: number): Promise<{ ok: boolean }> {
    const query = new URLSearchParams({ id, ch: String(ch), index: String(index) });
    return request<{ ok: boolean }>(`/relay/rule/del?${query.toString()}`, { method: 'POST' });
  },

  updateRelayRule(
    id: string,
    ch: number,
    index: number,
    rule: RelayRuleInput
  ): Promise<{ ok: boolean }> {
    const query = relayRuleQuery(id, ch, rule);
    query.set('index', String(index));
    return request<{ ok: boolean }>(`/relay/rule/update?${query.toString()}`, { method: 'POST' });
  },

  clearRelayRules(id: string, ch: number): Promise<{ ok: boolean }> {
    const query = new URLSearchParams({ id, ch: String(ch) });
    return request<{ ok: boolean }>(`/relay/rule/clear?${query.toString()}`, { method: 'POST' });
  },

  setRelayEnabled(id: string, ch: number, enabled: boolean): Promise<{ ok: boolean }> {
    const query = new URLSearchParams({ id, ch: String(ch), on: enabled ? '1' : '0' });
    return request<{ ok: boolean }>(`/relay/enabled?${query.toString()}`, { method: 'POST' });
  },

  getSettings(): Promise<SettingsResponse> {
    return request<SettingsResponse>('/settings');
  },

  saveSettings(
    lat: number,
    lon: number,
    city: string,
    calibration?: { from: number; to: number; liters: number }
  ): Promise<{ ok: boolean }> {
    const query = new URLSearchParams({ lat: String(lat), lon: String(lon), city });
    if (calibration) {
      query.set('cal_from', String(calibration.from));
      query.set('cal_to', String(calibration.to));
      query.set('cal_liters', String(calibration.liters));
    }
    return request<{ ok: boolean }>(`/settings?${query.toString()}`, { method: 'POST' });
  },

  getWaterUsage(range: '1h' | '24h' | '7d'): Promise<WaterUsageResponse> {
    return request<WaterUsageResponse>(`/water/usage?range=${range}`);
  },

  updateToken(name: string, patch: { newname?: string; ttl?: number }): Promise<{ ok: boolean; name: string }> {
    const query = new URLSearchParams({ name });
    if (patch.newname) query.set('newname', patch.newname);
    if (patch.ttl !== undefined) query.set('ttl', String(patch.ttl));
    return request<{ ok: boolean; name: string }>(`/tokens?${query.toString()}`, { method: 'PATCH' });
  },

  waterCommand(cmd: string, params: Record<string, string | number> = {}): Promise<{ ok: boolean; queued: string }> {
    const query = new URLSearchParams({ cmd });
    for (const [key, value] of Object.entries(params)) query.set(key, String(value));
    return request<{ ok: boolean; queued: string }>(`/water/command?${query.toString()}`, { method: 'POST' });
  }
};

export type { TokenInfo };
