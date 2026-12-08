import { useMemo, useState } from 'react';
import type { ReactNode } from 'react';
import { api } from '../api/client';
import { useAuth } from '../auth/AuthContext';
import { usePolling } from '../hooks/usePolling';
import { activeBits, ERROR_BITS, formatAge, formatUptime, waterAlarms } from '../lib/water';
import type { Alarm } from '../lib/water';
import type { Device, HealthResponse, LightState, WaterStateResponse } from '../api/types';

function Pill({ tone, children }: { tone: 'ok' | 'warn' | 'error' | 'off'; children: ReactNode }) {
  return <span className={`pill ${tone}`}>{children}</span>;
}

function Card({ title, to, right, children }: {
  title: string;
  to?: string;
  right?: ReactNode;
  children: ReactNode;
}) {
  const body = (
    <>
      <div className="card-head">
        <span>{title}</span>
        {right}
      </div>
      {children}
    </>
  );
  return to
    ? <a className="stat-card link" href={`#${to}`}>{body}</a>
    : <div className="stat-card">{body}</div>;
}

export default function OverviewSection() {
  const { can } = useAuth();
  const [water, setWater] = useState<WaterStateResponse | null>(null);
  const [waterError, setWaterError] = useState('');
  const [light, setLight] = useState<LightState | null>(null);
  const [lightOnline, setLightOnline] = useState(false);
  const [devices, setDevices] = useState<Device[] | null>(null);
  const [health, setHealth] = useState<HealthResponse | null>(null);

  const canWater = can('water');
  const canLight = can('light');
  const canDevices = can('devices');

  usePolling(async () => {
    if (!canWater) return;
    try {
      setWater(await api.getWaterState());
      setWaterError('');
    } catch (error) {
      setWaterError(error instanceof Error ? error.message : 'ошибка');
    }
  }, 3000, canWater);

  usePolling(async () => {
    if (!canLight) return;
    try {
      const result = await api.getLight();
      setLight(result.state);
      setLightOnline(true);
    } catch {
      setLightOnline(false);
    }
  }, 8000, canLight);

  usePolling(async () => {
    if (!canDevices) return;
    try {
      const result = await api.getDevices();
      setDevices(result.devices ?? []);
    } catch {
      setDevices([]);
    }
  }, 30000, canDevices);

  usePolling(async () => {
    try {
      setHealth(await api.getHealth());
    } catch {
      setHealth(null);
    }
  }, 30000);

  const alarms = useMemo<Alarm[]>(() => {
    const list: Alarm[] = [];
    if (canWater) {
      if (waterError && !water) {
        list.push({ level: 'error', source: 'water', text: `нет ответа API воды: ${waterError}` });
      } else {
        list.push(...waterAlarms(water));
      }
    }
    if (canLight && light !== null && !lightOnline) {
      list.push({ level: 'warn', source: 'light', text: 'свет не отвечает' });
    }
    return list;
  }, [canWater, canLight, water, waterError, light, lightOnline]);

  const errorCount = alarms.filter(item => item.level === 'error').length;
  const warnCount = alarms.filter(item => item.level === 'warn').length;
  const t = water?.t;

  const onlineDevices = devices ? devices.filter(device => device.online).length : null;
  const lightOn = light ? Math.max(light.ch2, light.ch3) > 0 : false;

  return (
    <section className="section">
      <div className="section-head">
        <div>
          <h2>Обзор</h2>
          <p className="muted">Сводка по всем доступным устройствам и сервисам</p>
        </div>
        <div className="toolbar">
          {health && <Pill tone="ok">сервер {formatUptime(health.uptime_s)}</Pill>}
        </div>
      </div>

      <div className={`alarm-panel ${errorCount ? 'bad' : warnCount ? 'warn' : 'ok'}`}>
        <div className="alarm-head">
          <b>
            {errorCount
              ? `${errorCount} тревог${warnCount ? `, ${warnCount} предупр.` : ''}`
              : warnCount
                ? `${warnCount} предупрежд.`
                : 'Тревог нет'}
          </b>
          {water && t && (
            <span className="muted small">
              данные станции: {water.age < 0 ? '—' : `${water.age} с назад`}
            </span>
          )}
        </div>
        {alarms.length ? (
          <ul className="alarm-list">
            {alarms.map((alarm, index) => (
              <li key={`${alarm.source}-${index}`} className={alarm.level}>
                <span className="alarm-dot" />
                {alarm.text}
              </li>
            ))}
          </ul>
        ) : (
          <p className="muted small">Все доступные сервисы отвечают, ошибок станции нет.</p>
        )}
      </div>

      <div className="card-grid">
        {canWater && (
          <Card
            title="Водяная станция"
            to="water"
            right={water?.link
              ? <Pill tone={water.age > 10 ? 'warn' : 'ok'}>{water.age > 10 ? `${water.age} с` : 'онлайн'}</Pill>
              : <Pill tone="off">нет связи</Pill>}
          >
            {t ? (
              <>
                <div className="card-value">
                  {t.p.toFixed(2)} <small>бар</small>
                </div>
                <div className="card-sub">
                  {t.temp.toFixed(1)} °C · насос {t.c1.toFixed(2)} A · полив {t.c2.toFixed(2)} A
                </div>
                <div className="card-flags">
                  <span className={t.online ? 'ok-text' : 'warn-text'}>
                    {t.online ? 'STM32 на связи' : 'STM32 нет связи'}
                  </span>
                  {t.e !== 0 && (
                    <span className="warn-text">
                      {activeBits(t.e, ERROR_BITS).map(item => item.label).join(', ')}
                    </span>
                  )}
                </div>
              </>
            ) : (
              <p className="muted">телеметрия ещё не получена</p>
            )}
          </Card>
        )}

        {canLight && (
          <Card
            title="Свет"
            to="light"
            right={<Pill tone={lightOnline ? (lightOn ? 'ok' : 'off') : 'error'}>
              {lightOnline ? (lightOn ? 'включён' : 'выключен') : 'нет связи'}
            </Pill>}
          >
            <div className="card-value">
              {light ? Math.max(light.ch2, light.ch3) : '—'} <small>/ 255</small>
            </div>
            <div className="card-sub">
              {light ? `${light.voltage.toFixed(2)} В${light.low_bat ? ' · батарея низкая' : ''}` : 'нет данных'}
            </div>
          </Card>
        )}

        {canDevices && (
          <Card
            title="Устройства"
            to="devices"
            right={<Pill tone={devices === null ? 'off' : onlineDevices ? 'ok' : 'warn'}>
              {devices === null ? '…' : `${onlineDevices} онлайн`}
            </Pill>}
          >
            <div className="card-value">
              {devices === null ? '—' : onlineDevices} <small>из {devices?.length ?? '—'}</small>
            </div>
            <div className="card-sub">DHCP, ARP и Wi-Fi-клиенты</div>
          </Card>
        )}

        <Card
          title="Сервер"
          right={<Pill tone={health ? 'ok' : 'error'}>{health ? 'работает' : 'нет ответа'}</Pill>}
        >
          <div className="card-value">
            {health ? formatUptime(health.uptime_s) : '—'}
          </div>
          <div className="card-sub">
            espapi{health?.rev ? ` · rev ${health.rev.slice(0, 8)}` : ''}
          </div>
        </Card>
      </div>

      {canWater && water && (
        <div className="card">
          <div className="card-head">
            <span>Станция: подробности</span>
            <a className="link-inline" href="#water">открыть →</a>
          </div>
          <div className="mini-grid">
            <div><span>Связь espapi ↔ станция</span><b>{water.link ? 'есть' : 'нет'}</b></div>
            <div><span>Последний кадр</span><b>{water.age < 0 ? '—' : formatAge(water.age)}</b></div>
            <div><span>Переподключений</span><b>{water.reconnects}</b></div>
            <div><span>Ошибки (биты)</span><b className={t?.e ? 'warn-text' : ''}>{t ? `0x${t.e.toString(16)}` : '—'}</b></div>
            <div><span>Статус (биты)</span><b>{t ? `0x${t.s.toString(16)}` : '—'}</b></div>
            <div><span>Пороги</span><b>{t?.have_settings ? `${t.pon.toFixed(1)} / ${t.poff.toFixed(1)} бар` : 'неизвестно'}</b></div>
          </div>
        </div>
      )}
    </section>
  );
}
