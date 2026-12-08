import { useEffect, useRef, useState } from 'react';
import { api } from '../api/client';
import type { LightState } from '../api/types';

export default function LightSection() {
  const [state, setState] = useState<LightState | null>(null);
  const [online, setOnline] = useState(false);
  const [error, setError] = useState('');
  const timer = useRef<number | undefined>(undefined);

  async function load() {
    try {
      const result = await api.getLight();
      setState(result.state);
      setOnline(true);
      setError('');
    } catch (err) {
      setOnline(false);
      setError(err instanceof Error ? err.message : 'нет связи');
    }
  }

  useEffect(() => {
    let alive = true;
    void load();
    const interval = window.setInterval(() => {
      if (alive) void load();
    }, 3000);
    return () => {
      alive = false;
      window.clearInterval(interval);
      if (timer.current) window.clearTimeout(timer.current);
    };
  }, []);

  function changeChannel(ch: 2 | 3, value: number) {
    setState(current => current ? { ...current, [ch === 2 ? 'ch2' : 'ch3']: value } : current);
    if (timer.current) window.clearTimeout(timer.current);
    timer.current = window.setTimeout(() => {
      void api.setLightChannel(ch, value).catch(err => {
        setError(err instanceof Error ? err.message : 'ошибка');
      });
    }, 120);
  }

  async function mode(next: 'off' | 'evening' | 'max' | 'night') {
    try {
      await api.setLightMode(next);
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  const ch2 = state?.ch2 ?? 0;
  const ch3 = state?.ch3 ?? 0;

  return (
    <section className="section">
      <div className="section-head">
        <div>
          <h2>Свет</h2>
          <p className="muted">Лампа 192.168.10.176</p>
        </div>
        <span className={`pill ${online ? 'ok' : 'off'}`}>{online ? 'онлайн' : 'нет связи'}</span>
      </div>

      {error && <div className="alert error">{error}</div>}

      <div className="stat-grid">
        <div className="stat"><span>Напряжение</span><b>{state ? `${state.voltage.toFixed(2)} В` : '—'}</b></div>
        <div className="stat"><span>Жёлтый</span><b>{state?.ch2 ?? '—'}</b></div>
        <div className="stat"><span>Белый</span><b>{state?.ch3 ?? '—'}</b></div>
        <div className="stat"><span>Батарея</span><b>{state?.low_bat ? 'низкая' : 'норма'}</b></div>
      </div>

      <div className="slider-row">
        <label>Жёлтый <b>{ch2}</b></label>
        <input
          type="range"
          min="0"
          max="255"
          value={ch2}
          onChange={event => changeChannel(2, Number(event.target.value))}
          onPointerUp={() => void load()}
        />
      </div>

      <div className="slider-row">
        <label>Белый <b>{ch3}</b></label>
        <input
          type="range"
          min="0"
          max="255"
          value={ch3}
          onChange={event => changeChannel(3, Number(event.target.value))}
          onPointerUp={() => void load()}
        />
      </div>

      <div className="toolbar">
        <button className="button" onClick={() => void mode('evening')}>Вечерний</button>
        <button className="button" onClick={() => void mode('max')}>Макс</button>
        <button className="button" onClick={() => void mode('off')}>Выкл</button>
        <button className="button" onClick={() => void mode('night')}>Ночник</button>
      </div>
    </section>
  );
}
