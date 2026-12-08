import { useState } from 'react';
import type { FormEvent } from 'react';
import { useAuth } from '../auth/AuthContext';

const ERROR_TEXT: Record<string, string> = {
  device_mismatch: 'Этот ключ уже использовался на другом устройстве и удалён. Создайте новый ключ.',
  key_expired: 'Срок действия ключа истёк, ключ удалён. Создайте новый.',
  device_id_required: 'Ключ привязан к устройству — откройте сайт в том же браузере, где он создан.',
  unauthorized: 'Неверный ключ',
  too_many_auth_failures: 'Слишком много попыток. Подождите 15 минут.'
};

export default function Login() {
  const { login } = useAuth();
  const [token, setToken] = useState('');
  const [remember, setRemember] = useState(true);
  const [busy, setBusy] = useState(false);
  const [error, setError] = useState('');

  async function submit(event: FormEvent) {
    event.preventDefault();
    if (!token.trim()) {
      setError('Введите ключ');
      return;
    }
    setBusy(true);
    setError('');
    try {
      await login(token.trim(), remember);
    } catch (err) {
      const code = err instanceof Error ? err.message : '';
      setError(ERROR_TEXT[code] ?? code ?? 'Неверный ключ');
    } finally {
      setBusy(false);
    }
  }

  return (
    <div className="login-page">
      <form className="login-card" onSubmit={submit}>
        <h1>IoT</h1>
        <p className="login-subtitle">Управление устройствами умного дома</p>

        <label className="field">
          <span>API-ключ</span>
          <input
            type="password"
            value={token}
            autoFocus
            autoComplete="off"
            spellCheck={false}
            onChange={event => setToken(event.target.value)}
            placeholder="X-Api-Key"
          />
        </label>

        <label className="checkline">
          <input
            type="checkbox"
            checked={remember}
            onChange={event => setRemember(event.target.checked)}
          />
          запомнить на этом устройстве
        </label>

        {error && <div className="alert error">{error}</div>}

        <button className="button primary block" type="submit" disabled={busy}>
          {busy ? 'Проверяю…' : 'Подключиться'}
        </button>
      </form>
    </div>
  );
}
