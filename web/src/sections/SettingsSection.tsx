import { useEffect, useState } from 'react';
import { api } from '../api/client';
import { useAuth } from '../auth/AuthContext';
import { formatMinutes, sunTimes } from '../lib/sun';

const PRESETS = [
  { city: 'Георгиевск', lat: 44.1517, lon: 43.4731 },
  { city: 'Москва', lat: 55.7558, lon: 37.6173 },
  { city: 'Санкт-Петербург', lat: 59.9343, lon: 30.3351 },
  { city: 'Сочи', lat: 43.6028, lon: 39.7342 },
  { city: 'Новосибирск', lat: 55.0084, lon: 82.9357 }
];

export default function SettingsSection() {
  const { can } = useAuth();
  const [lat, setLat] = useState('44.1517');
  const [lon, setLon] = useState('43.4731');
  const [city, setCity] = useState('Георгиевск');
  const [calFrom, setCalFrom] = useState('2.78');
  const [calTo, setCalTo] = useState('2.20');
  const [calLiters, setCalLiters] = useState('1.10');
  const [saving, setSaving] = useState(false);
  const [message, setMessage] = useState('');
  const [error, setError] = useState('');
  const canEdit = can('settings');

  useEffect(() => {
    api.getSettings()
      .then(result => {
        setLat(String(result.lat));
        setLon(String(result.lon));
        setCity(result.city);
        setCalFrom(String(result.cal_from));
        setCalTo(String(result.cal_to));
        setCalLiters(String(result.cal_liters));
      })
      .catch(err => setError(err instanceof Error ? err.message : 'ошибка'));
  }, []);

  const latNum = Number(lat.replace(',', '.'));
  const lonNum = Number(lon.replace(',', '.'));
  const valid = Number.isFinite(latNum) && Number.isFinite(lonNum) &&
                latNum >= -90 && latNum <= 90 && lonNum >= -180 && lonNum <= 180;
  const sun = valid ? sunTimes(new Date(), latNum, lonNum) : null;

  function applyPreset(value: string) {
    const preset = PRESETS.find(item => item.city === value);
    if (!preset) return;
    setCity(preset.city);
    setLat(String(preset.lat));
    setLon(String(preset.lon));
  }

  async function save() {
    if (!valid) {
      setError('Широта: −90…90, долгота: −180…180');
      return;
    }
    setError('');
    setMessage('');
    const from = Number(calFrom.replace(',', '.'));
    const to = Number(calTo.replace(',', '.'));
    const liters = Number(calLiters.replace(',', '.'));
    if (!(from > to && to > 0 && liters > 0)) {
      setError('Калибровка: давление «до» должно быть больше «после», объём — больше нуля');
      return;
    }
    setSaving(true);
    try {
      await api.saveSettings(latNum, lonNum, city.trim() || 'Без названия', {
        from, to, liters
      });
      setMessage('Сохранено');
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    } finally {
      setSaving(false);
    }
  }

  return (
    <section className="section">
      <div className="section-head">
        <div>
          <h2>Настройки</h2>
          <p className="muted">Световой день для таймлайнов реле</p>
        </div>
      </div>

      {error && <div className="alert error">{error}</div>}
      {message && <div className="alert ok">{message}</div>}

      <div className="card">
        <h3>Световой день</h3>
        <div className="row">
          <label className="field inline">
            <span>Город</span>
            <select className="input" value={city} onChange={event => applyPreset(event.target.value)}>
              {PRESETS.map(preset => (
                <option key={preset.city} value={preset.city}>{preset.city}</option>
              ))}
              {!PRESETS.some(preset => preset.city === city) && (
                <option value={city}>{city}</option>
              )}
            </select>
          </label>
          <label className="field inline">
            <span>Широта</span>
            <input className="input narrow" value={lat} onChange={event => setLat(event.target.value)} />
          </label>
          <label className="field inline">
            <span>Долгота</span>
            <input className="input narrow" value={lon} onChange={event => setLon(event.target.value)} />
          </label>
          <button className="button primary" disabled={!canEdit || saving} onClick={() => void save()}>
            {saving ? 'Сохраняю…' : 'Сохранить'}
          </button>
        </div>

        {sun && (
          <div className="sun-info">
            <span>Сегодня: восход <b>{formatMinutes(sun.sunrise)}</b></span>
            <span>закат <b>{formatMinutes(sun.sunset)}</b></span>
            <span>день <b>{formatMinutes(sun.sunset - sun.sunrise)}</b></span>
          </div>
        )}

        {!canEdit && (
          <p className="muted small">Для изменения нужен ключ с правом «settings».</p>
        )}
        <p className="muted small">
          Координаты используются только для отрисовки светового дня на таймлайне реле.
        </p>
      </div>

      <div className="card">
        <h3>Калибровка расхода воды</h3>
        <div className="row">
          <label className="field inline">
            <span>Давление «до», бар</span>
            <input className="input narrow" value={calFrom} onChange={event => setCalFrom(event.target.value)} />
          </label>
          <label className="field inline">
            <span>Давление «после», бар</span>
            <input className="input narrow" value={calTo} onChange={event => setCalTo(event.target.value)} />
          </label>
          <label className="field inline">
            <span>Вылилось, л</span>
            <input className="input narrow" value={calLiters} onChange={event => setCalLiters(event.target.value)} />
          </label>
          <button className="button primary" disabled={!canEdit || saving} onClick={() => void save()}>
            {saving ? 'Сохраняю…' : 'Сохранить'}
          </button>
        </div>
      </div>
    </section>
  );
}
