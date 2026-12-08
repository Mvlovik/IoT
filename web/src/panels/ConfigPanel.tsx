import { useEffect, useState } from 'react';
import { api, ApiError } from '../api/client';

interface Props {
  canWrite: boolean;
}

function pretty(text: string): string {
  try {
    return JSON.stringify(JSON.parse(text), null, 2);
  } catch {
    return text;
  }
}

export default function ConfigPanel({ canWrite }: Props) {
  const [text, setText] = useState('');
  const [etag, setEtag] = useState('');
  const [dirty, setDirty] = useState(false);
  const [loading, setLoading] = useState(true);
  const [saving, setSaving] = useState(false);
  const [message, setMessage] = useState<{ kind: 'ok' | 'error' | 'warn'; text: string } | null>(null);

  async function load() {
    setLoading(true);
    try {
      const config = await api.getConfig();
      setText(pretty(config.text));
      setEtag(config.etag);
      setDirty(false);
      setMessage(null);
    } catch (error) {
      setMessage({ kind: 'error', text: `Не удалось загрузить конфиг: ${error instanceof Error ? error.message : 'ошибка'}` });
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => {
    void load();
  }, []);

  async function save() {
    let body: string;
    try {
      const parsed = JSON.parse(text);
      if (typeof parsed !== 'object' || parsed === null || Array.isArray(parsed)) {
        throw new Error('корневой элемент должен быть объектом');
      }
      body = JSON.stringify(parsed);
    } catch (error) {
      setMessage({ kind: 'error', text: `Невалидный JSON: ${error instanceof Error ? error.message : 'ошибка'}` });
      return;
    }

    setSaving(true);
    try {
      const result = await api.putConfig(body, etag);
      setEtag(result.rev);
      setText(pretty(body));
      setDirty(false);
      setMessage({ kind: 'ok', text: `Сохранено. rev ${result.rev.slice(0, 12)}…` });
    } catch (error) {
      if (error instanceof ApiError && error.status === 412) {
        setMessage({ kind: 'warn', text: 'Конфликт версий: конфиг уже изменили. Нажмите «Обновить».' });
      } else {
        setMessage({ kind: 'error', text: `Ошибка сохранения: ${error instanceof Error ? error.message : 'ошибка'}` });
      }
    } finally {
      setSaving(false);
    }
  }

  function update(next: string) {
    setText(next);
    setDirty(true);
  }

  async function copy() {
    try {
      await navigator.clipboard.writeText(text);
      setMessage({ kind: 'ok', text: 'Скопировано' });
    } catch {
      setMessage({ kind: 'error', text: 'Не удалось скопировать' });
    }
  }

  function download() {
    const blob = new Blob([ text ], { type: 'application/json' });
    const link = document.createElement('a');
    link.href = URL.createObjectURL(blob);
    link.download = 'config.json';
    link.click();
    URL.revokeObjectURL(link.href);
  }

  return (
    <div className="panel">
      <div className="toolbar panel-toolbar">
        <button className="button primary" onClick={save} disabled={!canWrite || saving || loading}>
          {saving ? 'Сохраняю…' : 'Сохранить'}
        </button>
        <button className="button" onClick={() => void load()} disabled={loading}>Обновить</button>
        <button className="button subtle" onClick={() => update(pretty(text))}>Формат</button>
        <button className="button subtle" onClick={() => void copy()}>Копировать</button>
        <button className="button subtle" onClick={download}>Скачать</button>
      </div>

      {!canWrite && <div className="alert warn">Ключ может читать конфиг, но не записывать.</div>}
      {message && <div className={`alert ${message.kind}`}>{message.text}</div>}

      <textarea
        className="code-editor"
        value={text}
        onChange={event => update(event.target.value)}
        spellCheck={false}
        disabled={loading}
      />

      <div className="meta-row">
        <span>rev: <b>{etag ? `${etag.slice(0, 16)}…` : '—'}</b></span>
        <span>размер: <b>{new TextEncoder().encode(text).length} B</b></span>
        <span>изменено: <b className={dirty ? 'warn-text' : ''}>{dirty ? 'да' : 'нет'}</b></span>
        <a href="/espapi-ca.crt" target="_blank" rel="noreferrer">CA-сертификат</a>
      </div>
    </div>
  );
}
