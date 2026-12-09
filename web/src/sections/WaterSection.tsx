import { useEffect, useMemo, useState } from 'react';
import { api } from '../api/client';
import { useAuth } from '../auth/AuthContext';
import LineChart from '../components/LineChart';
import type { ChartSeries } from '../components/LineChart';
import UsageChart from '../components/UsageChart';
import { usePolling } from '../hooks/usePolling';
import {
  activeBits, clock, clockFull, ERROR_BITS, hasBit, STATUS_BITS, waterAlarms
} from '../lib/water';
import type { WaterLog, WaterPoint, WaterStateResponse, WaterUsageResponse } from '../api/types';

type Range = '5m' | '1h' | '24h' | '7d';

const RANGE_LABEL: Record<Range, string> = {
  '5m': '5 минут',
  '1h': '1 час',
  '24h': '24 часа',
  '7d': '7 дней'
};

export default function WaterSection() {
  const { can } = useAuth();
  const [state, setState] = useState<WaterStateResponse | null>(null);
  const [error, setError] = useState('');
  const [history, setHistory] = useState<WaterPoint[] | null>(null);
  const [range, setRange] = useState<Range>('5m');
  const [historyLoading, setHistoryLoading] = useState(false);
  const [historyError, setHistoryError] = useState('');
  const [notice, setNotice] = useState('');
  const [sending, setSending] = useState(false);
  const [ponDraft, setPonDraft] = useState('');
  const [poffDraft, setPoffDraft] = useState('');
  const [usage, setUsage] = useState<WaterUsageResponse | null>(null);
  const [usageRange, setUsageRange] = useState<'1h' | '24h' | '7d'>('24h');
  const [usageMode, setUsageMode] = useState<'rate' | 'total'>('rate');
  const [usageError, setUsageError] = useState('');
  const [logs, setLogs] = useState<WaterLog[] | null>(null);
  const [logsOpen, setLogsOpen] = useState(false);
  const [logsLoading, setLogsLoading] = useState(false);
  const [logsError, setLogsError] = useState('');

  const canControl = can('water_control');

  useEffect(() => {
    let alive = true;
    const loadUsage = () => {
      api.getWaterUsage(usageRange)
        .then(result => { if (alive) { setUsage(result); setUsageError(''); } })
        .catch(err => { if (alive) setUsageError(err instanceof Error ? err.message : 'ошибка'); });
    };
    void loadUsage();
    const timer = window.setInterval(loadUsage, 15000);
    return () => { alive = false; window.clearInterval(timer); };
  }, [usageRange]);

  useEffect(() => {
    if (!logsOpen) return;
    let alive = true;
    setLogsLoading(true);
    api.getWaterLogs(25)
      .then(result => { if (alive) { setLogs(result.logs ?? []); setLogsError(''); } })
      .catch(err => { if (alive) setLogsError(err instanceof Error ? err.message : 'ошибка'); })
      .finally(() => { if (alive) setLogsLoading(false); });
    return () => { alive = false; };
  }, [logsOpen]);

  usePolling(async () => {
    try {
      const next = await api.getWaterState();
      setState(next);
      setError('');
      if (next.t?.have_settings) {
        setPonDraft(value => value || next.t!.pon.toFixed(1));
        setPoffDraft(value => value || next.t!.poff.toFixed(1));
      }
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }, 2000);

  const alarms = useMemo(() => waterAlarms(state), [state]);
  const t = state?.t;
  const errors = t ? activeBits(t.e, ERROR_BITS) : [];
  const statuses = t ? activeBits(t.s, STATUS_BITS) : [];

  const pressureMax = t?.have_settings
    ? Math.max(t.poff * 1.35, t.p * 1.15, 1)
    : Math.max(t?.p ? t.p * 1.4 : 1, 1);
  const pressurePercent = t ? Math.min(100, (t.p / pressureMax) * 100) : 0;
  const ponPercent = t?.have_settings ? Math.min(100, (t.pon / pressureMax) * 100) : 0;
  const poffPercent = t?.have_settings ? Math.min(100, (t.poff / pressureMax) * 100) : 0;

  const showEnvelope = range === '24h' || range === '7d';

  const pressureSeries: ChartSeries[] = showEnvelope
    ? [
        { label: 'среднее', color: '#4ea1ff', get: point => point[1] },
        { label: 'мин', color: '#2f6fb3', get: point => point[7], dashed: true },
        { label: 'макс', color: '#7fc4ff', get: point => point[8], dashed: true }
      ]
    : [{ label: 'Давление', color: '#4ea1ff', get: point => point[1] }];

  const current1Series: ChartSeries[] = showEnvelope
    ? [
        { label: 'среднее', color: '#f0b429', get: point => point[2] },
        { label: 'макс', color: '#ff8c42', get: point => point[10], dashed: true }
      ]
    : [{ label: 'Насос', color: '#f0b429', get: point => point[2] }];

  const current2Series: ChartSeries[] = showEnvelope
    ? [
        { label: 'среднее', color: '#43c59e', get: point => point[3] },
        { label: 'макс', color: '#2ee6a8', get: point => point[12], dashed: true }
      ]
    : [{ label: 'Полив', color: '#43c59e', get: point => point[3] }];

  const envelope = useMemo(() => {
    if (!showEnvelope || !history || history.length === 0) return null;
    let pMin = Infinity;
    let pMax = -Infinity;
    let c1Max = 0;
    let c2Max = 0;
    for (const point of history) {
      if (point[7] < pMin) pMin = point[7];
      if (point[8] > pMax) pMax = point[8];
      if (point[10] > c1Max) c1Max = point[10];
      if (point[12] > c2Max) c2Max = point[12];
    }
    return {
      pMin: Number.isFinite(pMin) ? pMin : null,
      pMax: Number.isFinite(pMax) ? pMax : null,
      c1Max,
      c2Max
    };
  }, [history, showEnvelope]);

  // 5 минут (как история на ESP8266: 1500 точек по 200 мс) — живой график
  usePolling(async () => {
    try {
      const result = await api.getWaterHistory('5m');
      setHistory(result.points);
      setHistoryError('');
    } catch (err) {
      setHistoryError(err instanceof Error ? err.message : 'ошибка');
    }
  }, 15000, range === '5m');

  async function loadHistory(next: Range) {
    setRange(next);
    setHistoryLoading(true);
    setHistoryError('');
    try {
      const result = await api.getWaterHistory(next);
      setHistory(result.points);
    } catch (err) {
      setHistoryError(err instanceof Error ? err.message : 'ошибка');
    } finally {
      setHistoryLoading(false);
    }
  }

  async function sendCommand(cmd: string, label: string, params: Record<string, string | number> = {}) {
    if (!window.confirm(`${label}. Отправить команду на станцию?`)) return;
    setSending(true);
    setNotice('');
    try {
      const result = await api.waterCommand(cmd, params);
      setNotice(`Команда отправлена: ${result.queued}`);
    } catch (err) {
      setNotice(`Не отправлено: ${err instanceof Error ? err.message : 'ошибка'}`);
    } finally {
      setSending(false);
    }
  }

  function applyThresholds() {
    const pon = Number(ponDraft.replace(',', '.'));
    const poff = Number(poffDraft.replace(',', '.'));
    if (!Number.isFinite(pon) || !Number.isFinite(poff) || pon <= 0 || poff <= 0) {
      setNotice('Пороги должны быть положительными числами');
      return;
    }
    void sendCommand('set', `Пороги ${pon} / ${poff} бар`, { pon, poff });
  }

  return (
    <section className="section">
      <div className="section-head">
        <div>
          <h2>Водяная станция</h2>
          <p className="muted">ESP8266 + STM32 · 192.0.2.172 · UART 19200</p>
        </div>
        <div className="toolbar">
          <span className={`pill ${state?.link ? (state.age > 10 ? 'warn' : 'ok') : 'off'}`}>
            {state?.link ? (state.age > 10 ? `нет данных ${state.age} с` : 'онлайн') : 'нет связи'}
          </span>
          {state && <span className="muted small">переподключений: {state.reconnects}</span>}
        </div>
      </div>

      {error && <div className="alert error">Не удалось получить состояние: {error}</div>}

      <div className={`alarm-panel ${alarms.some(item => item.level === 'error') ? 'bad' : alarms.length ? 'warn' : 'ok'}`}>
        <div className="alarm-head">
          <b>{alarms.length ? 'Тревоги' : 'Тревог нет'}</b>
          {t && <span className="muted small">ошибки накапливаются с момента запуска STM32</span>}
        </div>
        {alarms.length ? (
          <ul className="alarm-list">
            {alarms.map((alarm, index) => (
              <li key={index} className={alarm.level}><span className="alarm-dot" />{alarm.text}</li>
            ))}
          </ul>
        ) : (
          <p className="muted small">Связь есть, ошибок нет.</p>
        )}
      </div>

      {t ? (
        <>
          <div className="pressure-block">
            <div className="pressure-value">
              <b>{t.p.toFixed(2)}</b>
              <span>бар</span>
            </div>
            <div className="pressure-scale">
              <div className="pressure-bar">
                <div className="pressure-fill" style={{ width: `${pressurePercent}%` }} />
                {t.have_settings && (
                  <>
                    <div className="pressure-mark on" style={{ left: `${ponPercent}%` }} title={`включение ${t.pon} бар`} />
                    <div className="pressure-mark off" style={{ left: `${poffPercent}%` }} title={`выключение ${t.poff} бар`} />
                  </>
                )}
              </div>
              <div className="pressure-labels">
                <span>0</span>
                {t.have_settings
                  ? <span>{t.pon.toFixed(1)} вкл · {t.poff.toFixed(1)} выкл</span>
                  : <span className="muted">пороги неизвестны</span>}
                <span>{pressureMax.toFixed(1)} бар</span>
              </div>
            </div>
          </div>

          <div className="stat-grid">
            <div className="stat"><span>Ток насоса</span><b>{t.c1.toFixed(3)} A</b><small>норма 2.0–7.0 A</small></div>
            <div className="stat"><span>Ток полива</span><b>{t.c2.toFixed(3)} A</b><small>норма 2.5–8.0 A</small></div>
            <div className="stat"><span>Температура</span><b>{t.temp.toFixed(1)} °C</b></div>
            <div className="stat">
              <span>Связь ESP ↔ STM32</span>
              <b className={t.online ? 'ok-text' : 'warn-text'}>{t.online ? 'есть' : 'нет'}</b>
              <small>UART 19200</small>
            </div>
          </div>

          {state?.usage && (
            <div className="card">
              <div className="card-head">
                <span>Потребление воды</span>
                <div className="seg">
                  {([ '1h', '24h', '7d' ] as const).map(item => (
                    <button
                      key={item}
                      type="button"
                      className={`seg-item ${usageRange === item ? 'active' : ''}`}
                      onClick={() => setUsageRange(item)}
                    >
                      {item === '1h' ? '1 час' : item === '24h' ? '24 часа' : '7 дней'}
                    </button>
                  ))}
                </div>
              </div>

              <div className="stat-grid">
                <div className="stat">
                  <span>За 24 часа</span>
                  <b>{(state.usage.day ?? 0).toFixed(1)} л</b>
                  <small>циклов: {state.usage.day_cycles}</small>
                </div>
                <div className="stat">
                  <span>За час</span>
                  <b>{(state.usage.hour ?? 0).toFixed(1)} л</b>
                  <small>циклов: {state.usage.hour_cycles}</small>
                </div>
                <div className="stat">
                  <span>Сейчас</span>
                  <b>{(state.usage.flow ?? 0).toFixed(2)} л/мин</b>
                </div>
                <div className="stat">
                  <span>Последний цикл</span>
                  <b>{(state.usage.last ?? 0).toFixed(2)} л</b>
                </div>
                <div className="stat">
                  <span>Всего</span>
                  <b>{(state.usage.total ?? 0).toFixed(1)} л</b>
                  <small>циклов: {state.usage.cycles}</small>
                </div>
              </div>

              <div className="row">
                <div className="seg">
                  <button
                    type="button"
                    className={`seg-item ${usageMode === 'rate' ? 'active' : ''}`}
                    onClick={() => setUsageMode('rate')}
                  >
                    расход
                  </button>
                  <button
                    type="button"
                    className={`seg-item ${usageMode === 'total' ? 'active' : ''}`}
                    onClick={() => setUsageMode('total')}
                  >
                    накопление
                  </button>
                </div>
                <span className="muted small">
                  {usageMode === 'total'
                    ? 'накопление, л'
                    : usageRange === '1h' ? 'литры за минуту'
                    : usageRange === '24h' ? 'литры за час'
                    : 'литры за сутки'}
                </span>
              </div>

              {usageError && <div className="alert error">{usageError}</div>}
              {usage && usage.points.length > 0 ? (
                <UsageChart
                  points={usage.points}
                  mode={usageMode}
                  type={usageRange === '1h' ? 'line' : 'bar'}
                  range={usageRange}
                />
              ) : (
                <p className="muted small">
                  {usage
                    ? 'Пока нет циклов за этот период — данные появятся после работы насоса.'
                    : 'Загружаю…'}
                </p>
              )}
              <p className="muted small">
                Оценка по давлению и циклам насоса. Калибровка — в «Настройках». Точность ±10–20%.
              </p>
            </div>
          )}

          <div className="card-grid">
            <div className="stat-card">
              <div className="card-head">
                <span>Насос ресивера</span>
                <span className={`pill ${hasBit(t.s, 0) ? 'ok' : 'off'}`}>{hasBit(t.s, 0) ? 'реле вкл' : 'реле выкл'}</span>
              </div>
              <div className="card-sub">
                запрос: {hasBit(t.s, 2) ? 'включить' : 'выключить'} · последняя сессия: {t.t1} с
              </div>
              <div className="card-sub muted small">
                событие: команда {t.p1c ? 'вкл' : 'выкл'}, факт {t.p1a ? 'вкл' : 'выкл'}
              </div>
            </div>

            <div className="stat-card">
              <div className="card-head">
                <span>Полив</span>
                <span className={`pill ${hasBit(t.s, 1) ? 'ok' : 'off'}`}>{hasBit(t.s, 1) ? 'реле вкл' : 'реле выкл'}</span>
              </div>
              <div className="card-sub">
                запрос: {hasBit(t.s, 3) ? 'включить' : 'выключить'} · последняя сессия: {t.t2} с
              </div>
              <div className="card-sub muted small">
                приоритет полива: {hasBit(t.s, 4) ? 'да' : 'нет'}
              </div>
            </div>
          </div>

          <div className="card">
            <div className="card-head"><span>Биты состояния</span></div>
            <div className="bit-grid">
              {STATUS_BITS.map(item => (
                <div key={item.bit} className={`bit ${hasBit(t.s, item.bit) ? 'on' : ''}`}>
                  <span className="bit-index">{item.bit}</span>
                  <span>{item.label}</span>
                </div>
              ))}
            </div>
            <div className="card-head"><span>Ошибки (0x{t.e.toString(16)})</span></div>
            {errors.length ? (
              <ul className="plain-list">
                {errors.map(item => (
                  <li key={item.bit}>
                    <b className="warn-text">{item.label}</b>
                    {item.hint && <span className="muted small"> — {item.hint}</span>}
                  </li>
                ))}
              </ul>
            ) : (
              <p className="muted small">нет активных битов</p>
            )}
            {statuses.length === 0 && <p className="muted small">состояние: 0x0</p>}
          </div>

          {canControl && (
            <div className="card">
              <div className="card-head">
                <span>Управление</span>
                <span className="muted small">право water_control</span>
              </div>
              {notice && <div className="alert ok">{notice}</div>}
              <div className="toolbar">
                <button className="button" disabled={sending} onClick={() => void sendCommand('pump_on', 'Включить насос ресивера')}>Насос вкл</button>
                <button className="button" disabled={sending} onClick={() => void sendCommand('pump_off', 'Выключить насос ресивера')}>Насос выкл</button>
                <button className="button" disabled={sending} onClick={() => void sendCommand('irr_on', 'Включить полив')}>Полив вкл</button>
                <button className="button" disabled={sending} onClick={() => void sendCommand('irr_off', 'Выключить полив')}>Полив выкл</button>
              </div>
              <div className="row">
                <label className="field">
                  <span>Включение, бар</span>
                  <input className="input" value={ponDraft} onChange={event => setPonDraft(event.target.value)} />
                </label>
                <label className="field">
                  <span>Выключение, бар</span>
                  <input className="input" value={poffDraft} onChange={event => setPoffDraft(event.target.value)} />
                </label>
                <button className="button primary" disabled={sending} onClick={applyThresholds}>Применить пороги</button>
              </div>
              <p className="muted small">Пороги сохраняются в flash STM32. Не меняйте их без необходимости.</p>
            </div>
          )}
        </>
      ) : (
        <div className="card"><p className="muted">Телеметрия ещё не получена.</p></div>
      )}

      <div className="card">
        <div className="card-head">
          <span>История</span>
          <div className="seg">
            {(Object.keys(RANGE_LABEL) as Range[]).map(item => (
              <button
                key={item}
                type="button"
                className={`seg-item ${range === item && history ? 'active' : ''}`}
                disabled={historyLoading}
                onClick={() => void loadHistory(item)}
              >
                {RANGE_LABEL[item]}
              </button>
            ))}
          </div>
        </div>

        {historyError && <div className="alert error">{historyError}</div>}

        {!history && !historyLoading && <p className="muted small">Загружаю…</p>}
        {historyLoading && <p className="muted small">Загружаю…</p>}

        {history && history.length > 0 && !historyLoading && (
          <>
            <div className="chart-grid">
              <div className="chart-block">
                <h4>Давление, бар</h4>
                <LineChart
                  points={history}
                  viewKey={range}
                  unit="бар"
                  seconds={range === '5m'}
                  xScale={range === '5m' ? 'index' : 'time'}
                  series={pressureSeries}
                />
              </div>
              <div className="chart-block">
                <h4>Ток насоса 1, A</h4>
                <LineChart
                  points={history}
                  viewKey={range}
                  unit="A"
                  zeroBased
                  seconds={range === '5m'}
                  xScale={range === '5m' ? 'index' : 'time'}
                  series={current1Series}
                />
              </div>
              <div className="chart-block">
                <h4>Ток насоса 2, A</h4>
                <LineChart
                  points={history}
                  viewKey={range}
                  unit="A"
                  zeroBased
                  seconds={range === '5m'}
                  xScale={range === '5m' ? 'index' : 'time'}
                  series={current2Series}
                />
              </div>
            </div>
            {showEnvelope && envelope && (
              <p className="muted small">
                За период: давление{' '}
                {envelope.pMin != null && envelope.pMax != null
                  ? `${envelope.pMin.toFixed(2)}–${envelope.pMax.toFixed(2)} бар`
                  : '—'}
                {' · '}макс. ток: насос 1 {envelope.c1Max.toFixed(2)} A,
                насос 2 {envelope.c2Max.toFixed(2)} A
              </p>
            )}
            <p className="muted small">
              точек: {history.length}
              {range === '5m' ? ' · обновление каждые 15 с' : ''}
              {' · '}ошибки станции: {history[history.length - 1][5]}
              {history.length < 3 && ' · данных пока мало, история накапливается'}
            </p>
          </>
        )}
        {history && history.length === 0 && !historyLoading && (
          <p className="muted small">
            Данных пока нет — станция только подключилась или срок хранения истёк.
          </p>
        )}
      </div>

      <details
        className="card"
        onToggle={event => setLogsOpen((event.currentTarget as HTMLDetailsElement).open)}
      >
        <summary className="card-head">
          <span>Журнал станции</span>
          <span className="muted small">грузится только при раскрытии</span>
        </summary>
        {logsError && <div className="alert error">{logsError}</div>}
        {logsLoading && <p className="muted small">Загружаю…</p>}
        {logs && logs.length > 0 && (
          <ul className="log-list">
            {logs.slice().reverse().map((item, index) => (
              <li key={index} className={`log-${item.c}`}>
                <span className="log-time">{clock(item.t)}</span>
                <span className="log-cat">{item.c}</span>
                <span className="log-msg">{item.m}</span>
              </li>
            ))}
          </ul>
        )}
        {logs && !logs.length && !logsLoading && <p className="muted small">пока пусто</p>}
      </details>

      {state && !state.link && (
        <p className="muted small">
          Последний кадр: {state.age < 0 ? 'никогда' : clockFull(Math.floor(Date.now() / 1000) - state.age)}.
          espapi переподключается автоматически.
        </p>
      )}
      {t && <p className="muted small">Обновлено: {clock(Math.floor(Date.now() / 1000))} · опрос раз в 2 с</p>}
    </section>
  );
}
