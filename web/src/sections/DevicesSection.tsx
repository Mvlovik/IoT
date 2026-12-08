import { useEffect, useState } from 'react';
import { api } from '../api/client';
import { useAuth } from '../auth/AuthContext';
import type { Device } from '../api/types';

export default function DevicesSection() {
  const { can } = useAuth();
  const canWake = can('wake');
  const [devices, setDevices] = useState<Device[]>([]);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');
  const [notice, setNotice] = useState('');
  const [waking, setWaking] = useState('');

  async function load() {
    try {
      const result = await api.getDevices();
      setDevices(result.devices ?? []);
      setError('');
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    } finally {
      setLoading(false);
    }
  }

  async function wake(device: Device) {
    if (!device.mac) return;
    setWaking(device.mac);
    setNotice('');
    try {
      await api.wakeDevice(device.mac);
      setNotice(`Wake-on-LAN отправлен: ${device.name || device.mac}`);
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка WOL');
    } finally {
      setWaking('');
    }
  }

  useEffect(() => {
    let alive = true;
    void load();
    const interval = window.setInterval(() => {
      if (alive) void load();
    }, 10000);
    return () => {
      alive = false;
      window.clearInterval(interval);
    };
  }, []);

  const columns = canWake ? 7 : 6;

  return (
    <section className="section">
      <div className="section-head">
        <div>
          <h2>Устройства</h2>
          <p className="muted">DHCP, ARP и Wi-Fi-клиенты роутера</p>
        </div>
        <button className="button" onClick={() => void load()} disabled={loading}>Обновить</button>
      </div>

      {error && <div className="alert error">{error}</div>}
      {notice && <div className="alert ok">{notice}</div>}

      <div className="table-wrap">
        <table className="table-cards">
          <thead>
            <tr>
              <th>Имя</th>
              <th>IP</th>
              <th>MAC</th>
              <th>Подключение</th>
              <th>Сигнал</th>
              <th>Статус</th>
              {canWake && <th>WOL</th>}
            </tr>
          </thead>
          <tbody>
            {devices.map(device => (
              <tr key={device.mac || device.ip}>
                <td data-label="Имя">{device.name || '—'}</td>
                <td data-label="IP">{device.ip || '—'}</td>
                <td className="mono" data-label="MAC">{device.mac || '—'}</td>
                <td data-label="Подключение">{device.wifi ? `Wi-Fi ${device.band || '?'} ГГц` : device.online ? 'LAN' : '—'}</td>
                <td data-label="Сигнал">{device.wifi ? `${device.signal} dBm` : '—'}</td>
                <td data-label="Статус" className={device.online ? 'ok-text' : 'muted'}>
                  {device.online ? 'онлайн' : device.lease ? 'офлайн (аренда)' : 'офлайн'}
                </td>
                {canWake && (
                  <td data-label="WOL">
                    <button
                      className="button tiny"
                      disabled={!device.mac || waking === device.mac}
                      onClick={() => void wake(device)}
                      title={device.mac ? `Отправить Wake-on-LAN на ${device.mac}` : 'Нет MAC'}
                    >
                      {waking === device.mac ? '…' : 'Разбудить'}
                    </button>
                  </td>
                )}
              </tr>
            ))}
            {!devices.length && !loading && (
              <tr><td colSpan={columns} className="muted center">нет данных</td></tr>
            )}
          </tbody>
        </table>
      </div>
    </section>
  );
}
