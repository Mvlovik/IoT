import { useEffect, useState } from 'react';
import { api } from '../api/client';
import type { RequestInfo } from '../api/types';

function formatTime(seconds: number): string {
  return new Date(seconds * 1000).toLocaleString();
}

export default function LogPanel() {
  const [requests, setRequests] = useState<RequestInfo[]>([]);
  const [total, setTotal] = useState(0);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');

  async function load() {
    setLoading(true);
    try {
      const result = await api.getRequests(10);
      setRequests((result.records ?? []).slice().reverse());
      setTotal(result.total ?? 0);
      setError('');
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => {
    void load();
  }, []);

  async function download() {
    try {
      const result = await api.fetchRequests(150);
      const blob = new Blob([ JSON.stringify(result, null, 2) ], { type: 'application/json' });
      const link = document.createElement('a');
      link.href = URL.createObjectURL(blob);
      link.download = 'esp32-requests.json';
      link.click();
      URL.revokeObjectURL(link.href);
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  return (
    <div className="panel">
      <div className="toolbar panel-toolbar">
        <button className="button" onClick={() => void load()} disabled={loading}>Обновить</button>
        <button className="button subtle" onClick={() => void download()}>Скачать файл</button>
        <span className="muted small">в памяти: {total} (до 150)</span>
      </div>

      {error && <div className="alert error">{error}</div>}

      <div className="table-wrap">
        <table className="table-cards">
          <thead>
            <tr>
              <th>Время</th>
              <th>Метод</th>
              <th>Путь</th>
              <th>Код</th>
              <th>IP</th>
            </tr>
          </thead>
          <tbody>
            {requests.map((request, index) => (
              <tr key={`${request.ts}-${index}`}>
                <td data-label="Время">{formatTime(request.ts)}</td>
                <td data-label="Метод">{request.method}</td>
                <td className="mono" data-label="Путь">{request.path}</td>
                <td data-label="Код" className={request.status === 200 ? 'ok-text' : 'warn-text'}>{request.status}</td>
                <td className="mono" data-label="IP">{request.ip}</td>
              </tr>
            ))}
            {!requests.length && !loading && (
              <tr><td colSpan={5} className="muted center">пока нет записей</td></tr>
            )}
          </tbody>
        </table>
      </div>
    </div>
  );
}
