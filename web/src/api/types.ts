export type Permission =
  | 'config_read'
  | 'config_write'
  | 'light'
  | 'devices'
  | 'wake'
  | 'water'
  | 'water_control'
  | 'relays'
  | 'settings'
  | 'telemetry'
  | 'admin'
  | `relay_${string}`;

export interface Identity {
  name: string;
  role: string;
  perms: string;
}

export interface ConfigResult {
  text: string;
  etag: string;
}

export interface LightState {
  ch2: number;
  ch3: number;
  voltage: number;
  low_bat: boolean;
}

export interface Device {
  name: string;
  ip: string;
  mac: string;
  online: boolean;
  wifi: boolean;
  band: string;
  signal: number;
  lease: boolean;
}

export interface TokenInfo {
  name: string;
  role: string;
  type: string;
  perms: string;
  expires?: number;
  ttl?: number;
  bind?: boolean;
  device?: string;
  last_seen?: number;
  blocked?: boolean;
  block_reason?: string;
  blocked_at?: number;
  blocked_device?: string;
}

export interface RequestInfo {
  ts: number;
  time_utc: string;
  method: string;
  path: string;
  status: number;
  user: string;
  ip: string;
}

export interface TokensResponse {
  ok: boolean;
  tokens: TokenInfo[];
}

export interface DevicesResponse {
  ok: boolean;
  total: number;
  devices: Device[];
}

export interface RequestsResponse {
  ok: boolean;
  total: number;
  records: RequestInfo[];
}

export interface LightResponse {
  ok: boolean;
  state: LightState;
}

export interface CreateTokenResponse {
  ok: boolean;
  name: string;
  role: string;
  perms: string;
  token: string;
  expires?: number;
  bind?: boolean;
}

export interface WaterTelemetry {
  p: number;
  c1: number;
  c2: number;
  temp: number;
  e: number;
  s: number;
  online: boolean;
  p1c: number;
  p1a: number;
  p2c: number;
  p2a: number;
  t1: number;
  t2: number;
  pon: number;
  poff: number;
  have_settings: boolean;
}

export interface WaterLog {
  c: string;
  m: string;
  t: number;
}

export interface WaterStateResponse {
  ok: boolean;
  link: boolean;
  reconnects: number;
  age: number;
  can_control: boolean;
  t?: WaterTelemetry;
  usage?: WaterUsageState;
  logs?: WaterLog[];
}

/**
 * [ts, pressure, current1, current2, temperature, errors, status,
 *  pressureMin, pressureMax, current1Min, current1Max, current2Min, current2Max]
 */
export type WaterPoint = [
  number, number, number, number, number, number, number,
  number, number, number, number, number, number
];

export interface WaterHistoryResponse {
  ok: boolean;
  range: string;
  points: WaterPoint[];
}

export interface BatteryResponse {
  ok: boolean;
  present: boolean;
  name: string;
  mv: number;
  pct: number;
  rssi: number;
  ts: number;
  age: number;
  online: boolean;
}

export interface RelayRule {
  ch: number;
  days: string;
  on: string;
  off: string;
  on_mode: number;   // 0 = время, 1 = солнце
  on_anchor: number; // 0 = восход, 1 = закат
  on_offset: number;
  off_mode: number;
  off_anchor: number;
  off_offset: number;
}

export interface RelaySchedule {
  ch: number;
  enabled: boolean;
}

export interface RelayManual {
  ch: number;
  until: number;
}

export interface RelayUnit {
  id: string;
  name: string;
  host: string;
  port: number;
  channels: number;
  can_control: boolean;
  rules: RelayRule[];
  schedules: RelaySchedule[];
  manual?: RelayManual[];
}

export interface SettingsResponse {
  ok: boolean;
  lat: number;
  lon: number;
  city: string;
  cal_from: number;
  cal_to: number;
  cal_liters: number;
}

export interface WaterUsageState {
  day: number;
  day_cycles: number;
  hour: number;
  hour_cycles: number;
  flow: number;
  last: number;
  cycles: number;
  total: number;
}

export interface UsagePoint {
  t: number;
  l: number;
  c: number;
}

export interface WaterUsageResponse {
  ok: boolean;
  range: string;
  total: number;
  cycles: number;
  flow: number;
  last: number;
  points: UsagePoint[];
}

export interface RelaysResponse {
  ok: boolean;
  admin: boolean;
  relays: RelayUnit[];
}

export interface RelayChannelState {
  ch: number;
  on: number;
}

export interface RelayStateResponse {
  ok: boolean;
  name?: string;
  channels: RelayChannelState[];
}

export interface HealthResponse {
  ok: boolean;
  service: string;
  rev: string;
  uptime_s: number;
  time: number;
}

export function permsList(perms: string): string[] {
  return perms.split(',').map(p => p.trim()).filter(Boolean);
}
