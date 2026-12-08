import type { BatteryResponse } from '../api/types';

interface Props {
  data: BatteryResponse | null;
  error: string;
}

function ago(seconds: number): string {
  if (seconds < 0) return '—';
  if (seconds < 60) return 'только что';
  const minutes = Math.floor(seconds / 60);
  if (minutes < 60) return `${minutes} мин назад`;
  const hours = Math.floor(minutes / 60);
  if (hours < 24) return `${hours} ч назад`;
  return `${Math.floor(hours / 24)} дн назад`;
}

export default function BatteryCard({ data, error }: Props) {
  const present = !!data?.present;
  const pct = present ? Math.max(0, Math.min(100, data!.pct)) : 0;
  const state = !present ? '' : data!.online ? 'ok' : 'warn';
  const label = !present ? 'нет данных' : data!.online ? 'на связи' : 'нет связи';

  return (
    <div className="card battery-card">
      <div className="card-head">
        <span>ESP32-C5 · батарея</span>
        <span className={`pill ${state}`}>{label}</span>
      </div>

      {error && <div className="alert error">{error}</div>}

      {present ? (
        <>
          <div className="battery-main">
            <b className="battery-volt">{(data!.mv / 1000).toFixed(2)} В</b>
            <span className="battery-pct">{pct}%</span>
          </div>
          <div className="battery-bar">
            <span
              className={pct <= 20 ? 'low' : pct <= 50 ? 'mid' : ''}
              style={{ width: `${pct}%` }}
            />
          </div>
          <div className="battery-meta">
            <span>обновлено {ago(data!.age)}</span>
            {data!.rssi ? <span>RSSI {data!.rssi} dBm</span> : null}
            {data!.name ? <span>ключ {data!.name}</span> : null}
          </div>
          <p className="muted small">
            Напряжение измеряется через делитель на ESP32-C5. Процент — оценка
            по заданным порогам.
          </p>
        </>
      ) : (
        <p className="muted small">
          ESP32-C5 ещё не присылал данные о батарее. После прошивки и подключения
          делителя значение появится здесь.
        </p>
      )}
    </div>
  );
}
