import { useEffect, useState } from 'react';
import type { CSSProperties, MouseEvent as ReactMouseEvent } from 'react';
import { createPortal } from 'react-dom';
import { api } from '../api/client';
import type { RelayUnit, TokenInfo } from '../api/types';
import Modal from '../components/Modal';
import PermissionChecks from '../components/PermissionChecks';

const DEFAULT_PERMS: string[] = [ 'config_read', 'config_write', 'light' ];

const PERM_SHORT: Record<string, string> = {
  config_read: 'конфиг',
  config_write: 'запись',
  light: 'свет',
  water: 'вода',
  water_control: 'управление',
  devices: 'устройства',
  wake: 'Wake-on-LAN',
  relays: 'реле',
  settings: 'настройки',
  telemetry: 'телеметрия'
};

const PERM_LABEL: Record<string, string> = {
  config_read: 'чтение конфига',
  config_write: 'запись конфига',
  light: 'свет (подсветка)',
  water: 'водяная станция: мониторинг',
  water_control: 'водяная станция: управление',
  devices: 'устройства в сети',
  wake: 'Wake-on-LAN (будить устройства)',
  relays: 'реестр реле',
  settings: 'настройки (световой день, калибровка)',
  telemetry: 'телеметрия устройства (батарея)'
};

const PERM_GROUPS: Array<{ id: string; label: string; items: string[] }> = [
  { id: 'router', label: 'Роутер', items: [ 'devices', 'wake' ] },
  { id: 'light', label: 'Свет', items: [ 'light' ] },
  { id: 'water', label: 'Водяная станция', items: [ 'water', 'water_control' ] },
  { id: 'telemetry', label: 'Телеметрия', items: [ 'telemetry' ] },
  { id: 'system', label: 'Система', items: [ 'config_read', 'config_write', 'relays', 'settings' ] }
];

const TTL_OPTIONS = [
  { value: 3600, label: '1 час' },
  { value: 86400, label: '24 часа' },
  { value: 7 * 86400, label: '7 дней' },
  { value: 30 * 86400, label: '30 дней' },
  { value: 0, label: 'бессрочно' }
];

function splitPerms(value: string): string[] {
  return value.split(',').map(item => item.trim()).filter(Boolean);
}

function normalize(list: string[]): string[] {
  const set = new Set(list);
  if (set.has('water_control')) set.add('water');
  if (!set.has('water')) set.delete('water_control');
  if (set.has('wake')) set.add('devices');
  return Array.from(set);
}

function lastSeenLabel(ts?: number): string {
  if (!ts) return '—';
  const now = Math.floor(Date.now() / 1000);
  const diff = Math.max(0, now - ts);
  if (diff < 60) return 'только что';
  if (diff < 3600) return `${Math.floor(diff / 60)} мин назад`;
  if (diff < 86400) return `${Math.floor(diff / 3600)} ч назад`;
  const date = new Date(ts * 1000);
  return `${date.toLocaleDateString('ru-RU', { day: '2-digit', month: '2-digit' })}, ` +
         date.toLocaleTimeString('ru-RU', { hour: '2-digit', minute: '2-digit' });
}

function blockedWhen(ts?: number): string {
  if (!ts) return '';
  const date = new Date(ts * 1000);
  return `${date.toLocaleDateString('ru-RU', { day: '2-digit', month: '2-digit' })}, ` +
         date.toLocaleTimeString('ru-RU', { hour: '2-digit', minute: '2-digit' });
}

function ttlLabel(token: TokenInfo): string {
  if (token.type === 'one-time') return 'одноразовый';
  if (!token.expires) return 'бессрочно';
  if (!token.ttl || token.ttl <= 0) return 'истёк';
  if (token.ttl < 3600) return `${Math.max(1, Math.ceil(token.ttl / 60))} мин`;
  if (token.ttl < 86400) return `${Math.ceil(token.ttl / 3600)} ч`;
  return `${Math.ceil(token.ttl / 86400)} д`;
}

export default function KeysSection() {
  const [tokens, setTokens] = useState<TokenInfo[]>([]);
  const [loading, setLoading] = useState(true);
  const [error, setError] = useState('');
  const [notice, setNotice] = useState('');
  const [name, setName] = useState('');
  const [perms, setPerms] = useState<string[]>(DEFAULT_PERMS);
  const [ttl, setTtl] = useState(86400);
  const [newToken, setNewToken] = useState<string | null>(null);
  const [saving, setSaving] = useState<string | null>(null);
  const [menu, setMenu] = useState<{ token: TokenInfo; anchor: HTMLElement } | null>(null);
  const [, setTick] = useState(0);
  const [relayUnits, setRelayUnits] = useState<RelayUnit[]>([]);
  const [editToken, setEditToken] = useState<TokenInfo | null>(null);
  const [editName, setEditName] = useState('');
  const [editTtl, setEditTtl] = useState('');

  async function load() {
    try {
      const result = await api.getTokens();
      setTokens(result.tokens ?? []);
      setError('');
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    } finally {
      setLoading(false);
    }
  }

  useEffect(() => {
    void load();
    api.getRelays()
      .then(result => setRelayUnits(result.relays ?? []))
      .catch(() => setRelayUnits([]));
  }, []);

  function permLabel(permission: string): string {
    if (PERM_LABEL[permission]) return PERM_LABEL[permission];
    const match = permission.match(/^relay_(r\d+)(_ctl)?$/);
    if (match) {
      const unit = relayUnits.find(item => item.id === match[1]);
      return `${unit?.name ?? match[1]}: ${match[2] ? 'управление' : 'просмотр'}`;
    }
    return permission;
  }

  function permShort(permission: string): string {
    if (PERM_SHORT[permission]) return PERM_SHORT[permission];
    const match = permission.match(/^relay_(r\d+)(_ctl)?$/);
    if (match) {
      const unit = relayUnits.find(item => item.id === match[1]);
      return `${unit?.name ?? match[1]}${match[2] ? ' ⚡' : ''}`;
    }
    return permission;
  }

  useEffect(() => {
    if (!menu) return;

    const inside = (event: Event, className: string) =>
      event.composedPath().some(node =>
        node instanceof Element && node.classList.contains(className));

    const onDown = (event: PointerEvent) => {
      if (inside(event, 'perm-pop') || inside(event, 'perm-add')) return;
      setMenu(null);
    };
    const onKey = (event: KeyboardEvent) => {
      if (event.key === 'Escape') setMenu(null);
    };
    // не закрываем при прокрутке — только пересчитываем позицию под кнопкой
    const reposition = (event: Event) => {
      if (event.type === 'scroll' && inside(event, 'perm-pop')) return;
      setTick(value => value + 1);
    };

    document.addEventListener('pointerdown', onDown, true);
    document.addEventListener('keydown', onKey);
    window.addEventListener('scroll', reposition, true);
    window.addEventListener('resize', reposition);
    return () => {
      document.removeEventListener('pointerdown', onDown, true);
      document.removeEventListener('keydown', onKey);
      window.removeEventListener('scroll', reposition, true);
      window.removeEventListener('resize', reposition);
    };
  }, [menu]);

  async function create() {
    if (!/^[A-Za-z0-9_.-]{1,32}$/.test(name)) {
      setError('Имя: A-Z, 0-9, _ . - (до 32 символов)');
      return;
    }
    const list = normalize(perms);
    if (!list.length) {
      setError('Выберите хотя бы одно право');
      return;
    }
    try {
      const result = await api.createToken(name, list.join(','), { ttl, bind: true });
      setName('');
      setNotice('');
      setError('');
      setNewToken(result.token);
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  async function togglePerm(token: TokenInfo, permission: string) {
    if (saving) return;
    const current = splitPerms(token.perms);
    const has = current.includes(permission);
    let next = has ? current.filter(item => item !== permission) : [ ...current, permission ];
    next = normalize(next);
    if (!next.length) {
      setError('У ключа должно остаться хотя бы одно право');
      return;
    }
    const value = next.join(',');
    if (value === token.perms) return;

    setError('');
    setSaving(token.name);
    setTokens(list => list.map(item => item.name === token.name ? { ...item, perms: value } : item));
    try {
      await api.setTokenPerms(token.name, value);
      setNotice(`«${token.name}»: права обновлены`);
    } catch (err) {
      setTokens(list => list.map(item =>
        item.name === token.name ? { ...item, perms: token.perms } : item));
      setError(err instanceof Error ? err.message : 'не удалось сохранить права');
    } finally {
      setSaving(null);
    }
  }

  function openMenu(event: ReactMouseEvent<HTMLButtonElement>, token: TokenInfo) {
    event.stopPropagation();
    const anchor = event.currentTarget;
    setMenu(current => current && current.token.name === token.name
      ? null
      : { token, anchor });
  }

  function openEdit(token: TokenInfo) {
    setEditToken(token);
    setEditName(token.name);
    setEditTtl('');
  }

  async function saveEdit() {
    if (!editToken) return;
    if (!/^[A-Za-z0-9_.-]{1,32}$/.test(editName)) {
      setError('Имя: A-Z, 0-9, _ . - (до 32 символов)');
      return;
    }
    try {
      await api.updateToken(editToken.name, {
        newname: editName !== editToken.name ? editName : undefined,
        ttl: editTtl === '' ? undefined : Number(editTtl)
      });
      setEditToken(null);
      setNotice(`«${editToken.name}» обновлён`);
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  async function bindToThis(token: TokenInfo) {
    if (!window.confirm(
      `Привязать «${token.name}» к этому браузеру?\n\nВход этим ключом с другого устройства заблокирует ключ.`
    )) return;
    try {
      await api.bindToken(token.name);
      setNotice(`«${token.name}» привязан к этому устройству`);
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  async function unblock(token: TokenInfo) {
    if (!window.confirm(
      `Разблокировать «${token.name}»?\n\nКлюч будет отвязан от старого устройства. ` +
      'Следующий вход привяжет его к новому устройству.'
    )) return;
    setSaving(token.name);
    setError('');
    setNotice('');
    try {
      await api.unblockToken(token.name);
      setNotice(`Ключ «${token.name}» разблокирован. Войдите с него на нужном устройстве.`);
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    } finally {
      setSaving(null);
    }
  }

  async function revoke(token: TokenInfo) {
    if (!window.confirm(`Отозвать ключ «${token.name}»?`)) return;
    try {
      await api.deleteToken(token.name);
      setNotice(`Ключ «${token.name}» отозван`);
      setMenu(null);
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  const menuToken = menu ? tokens.find(item => item.name === menu.token.name) ?? null : null;
  const groups = [ ...PERM_GROUPS ];
  if (relayUnits.length) {
    groups.push({
      id: 'relay',
      label: 'Реле',
      items: relayUnits.flatMap(unit => [ `relay_${unit.id}`, `relay_${unit.id}_ctl` ])
    });
  }

  let popStyle: CSSProperties = {};
  if (menu) {
    if (window.innerWidth <= 720) {
      popStyle = { left: 8, right: 8, bottom: 8, width: 'auto', maxHeight: '60vh' };
    } else {
      const rect = menu.anchor.getBoundingClientRect();
      popStyle = {
        left: Math.max(8, Math.min(rect.left, window.innerWidth - 272)),
        top: Math.max(8, Math.min(rect.bottom + 6, window.innerHeight - 350))
      };
    }
  }

  return (
    <section className="section">
      <div className="section-head">
        <div>
          <h2>Ключи</h2>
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
              <th>Права</th>
              <th>Срок</th>
              <th>Последний вход</th>
              <th>Устройство</th>
              <th />
            </tr>
          </thead>
          <tbody>
            {tokens.map(token => {
              const active = splitPerms(token.perms);
              const isAdmin = token.role === 'admin';
              return (
                <tr key={token.name} className={saving === token.name ? 'saving' : ''}>
                  <td data-label="Имя">
                    <b>{token.name}</b>
                    <div className="muted small">{isAdmin ? 'Администратор' : token.role}</div>
                  </td>
                  <td data-label="Права">
                    <div className="perm-chips">
                      {isAdmin ? (
                        <span className="perm-chip on" title="Администратор имеет все права">
                          все права
                        </span>
                      ) : (
                        <>
                          {active.map(item => (
                            <button
                              key={item}
                              type="button"
                              className="perm-chip on"
                              title={`Убрать: ${permLabel(item)}`}
                              disabled={saving === token.name}
                              onClick={() => void togglePerm(token, item)}
                            >
                              {permShort(item)}
                              <span className="perm-x">×</span>
                            </button>
                          ))}
                          <button
                            type="button"
                            className="perm-add"
                            title="Добавить право"
                            disabled={saving === token.name}
                            onClick={event => openMenu(event, token)}
                          >
                            +
                          </button>
                        </>
                      )}
                    </div>
                  </td>
                  <td className="small" data-label="Срок">{ttlLabel(token)}</td>
                  <td className="small" data-label="Последний вход">
                    {token.last_seen ? lastSeenLabel(token.last_seen) : <span className="muted">—</span>}
                  </td>
                  <td className="small" data-label="Устройство">
                    {token.blocked ? (
                      <div title={token.blocked_device ? `Устройство: ${token.blocked_device}` : undefined}>
                        <span className="pill off">заблокирован</span>
                        <div className="muted small">
                          {token.block_reason === 'device_mismatch'
                            ? 'повторная авторизация с другого устройства'
                            : 'блокировка'}
                          {token.blocked_at ? ` · ${blockedWhen(token.blocked_at)}` : ''}
                        </div>
                      </div>
                    ) : token.bind
                      ? (token.device ? <span className="ok-text">привязан</span> : <span className="muted">не активирован</span>)
                      : (
                        <button className="button tiny" onClick={() => void bindToThis(token)}>
                          привязать
                        </button>
                      )}
                  </td>
                  <td className="right nowrap" data-label="">
                    {token.blocked && (
                      <button
                        className="button tiny"
                        onClick={() => void unblock(token)}
                        disabled={saving === token.name}
                      >
                        Разблокировать
                      </button>
                    )}
                    <button className="button tiny" onClick={() => openEdit(token)}>
                      Изменить
                    </button>
                    <button className="button tiny danger" onClick={() => void revoke(token)}>
                      Отозвать
                    </button>
                  </td>
                </tr>
              );
            })}
            {!tokens.length && !loading && (
              <tr><td colSpan={6} className="muted center">ключей нет</td></tr>
            )}
          </tbody>
        </table>
      </div>

      <div className="card">
        <h3>Создать ключ</h3>
        <div className="row">
          <input
            className="input"
            value={name}
            placeholder="имя (например, phone)"
            onChange={event => setName(event.target.value)}
          />
          <label className="field inline">
            <span>Срок действия</span>
            <select
              className="input"
              value={ttl}
              onChange={event => setTtl(Number(event.target.value))}
            >
              {TTL_OPTIONS.map(option => (
                <option key={option.value} value={option.value}>{option.label}</option>
              ))}
            </select>
          </label>
        </div>
        <PermissionChecks value={perms} onChange={setPerms} />
        <p className="muted small">
          Администраторы добавляются только через LuCI на роутере (локальная сеть).
        </p>
        <button className="button primary" onClick={() => void create()}>Создать ключ</button>
      </div>

      {newToken && (
        <Modal title="Новый API-ключ" onClose={() => setNewToken(null)}>
          <p>Ключ показывается один раз. Скопируйте его на устройство.</p>
          <input className="input mono" readOnly value={newToken} />
          <div className="row end">
            <button className="button" onClick={() => void navigator.clipboard.writeText(newToken)}>
              Копировать
            </button>
            <button className="button primary" onClick={() => setNewToken(null)}>Готово</button>
          </div>
        </Modal>
      )}

      {editToken && (
        <Modal title={`Изменить «${editToken.name}»`} onClose={() => setEditToken(null)}>
          <label className="field">
            <span>Имя ключа</span>
            <input className="input" value={editName} onChange={event => setEditName(event.target.value)} />
          </label>
          <label className="field">
            <span>Срок действия</span>
            <select className="input" value={editTtl} onChange={event => setEditTtl(event.target.value)}>
              <option value="">не менять</option>
              <option value="3600">1 час</option>
              <option value="86400">24 часа</option>
              <option value="604800">7 дней</option>
              <option value="2592000">30 дней</option>
              <option value="0">бессрочно</option>
            </select>
          </label>
          <div className="row end">
            <button className="button" onClick={() => setEditToken(null)}>Отмена</button>
            <button className="button primary" onClick={() => void saveEdit()}>Сохранить</button>
          </div>
        </Modal>
      )}

      {menu && menuToken && createPortal(
        <div
          className="perm-pop"
          style={popStyle}
        >
          <div className="perm-pop-head">
            <span>{menuToken.name}</span>
            <button type="button" className="perm-close" onClick={() => setMenu(null)}>×</button>
          </div>
          {groups.map(group => (
            <div className="perm-group" key={group.id}>
              <div className="perm-group-title">{group.label}</div>
              {group.items.map(permission => (
                <label className="perm-option" key={permission}>
                  <input
                    type="checkbox"
                    checked={splitPerms(menuToken.perms).includes(permission)}
                    disabled={saving === menuToken.name}
                    onChange={() => void togglePerm(menuToken, permission)}
                  />
                  <span>{permLabel(permission)}</span>
                </label>
              ))}
            </div>
          ))}
        </div>,
        document.body
      )}
    </section>
  );
}
