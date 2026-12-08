import { useEffect, useMemo, useState } from 'react';
import { api } from '../api/client';
import DayTimeline from '../components/DayTimeline';
import type { TimelinePatch } from '../components/DayTimeline';
import Modal from '../components/Modal';
import { usePolling } from '../hooks/usePolling';
import { formatMinutes, hhmmToMinutes, minutesNow, sunTimes } from '../lib/sun';
import type { RelayRule, RelayStateResponse, RelayUnit } from '../api/types';

const DAYS = [
  { value: 1, label: 'Пн' },
  { value: 2, label: 'Вт' },
  { value: 3, label: 'Ср' },
  { value: 4, label: 'Чт' },
  { value: 5, label: 'Пт' },
  { value: 6, label: 'Сб' },
  { value: 7, label: 'Вс' }
];

const STORAGE_KEY = 'iot.relay.expanded';

function parseDays(value: string): number[] {
  return value.split(',').map(item => Number(item.trim())).filter(item => item >= 1 && item <= 7);
}

function daysLabel(days: string): string {
  const list = parseDays(days);
  if (list.length === 7) return 'каждый день';
  return DAYS.filter(day => list.includes(day.value)).map(day => day.label).join(' ');
}

type EdgeBinding = 'time' | 'sunrise' | 'sunset';

interface AddRuleParams {
  days: string;
  on: string;
  off: string;
  on_mode: 'time' | 'sun';
  on_anchor: 'sunrise' | 'sunset';
  on_offset: number;
  off_mode: 'time' | 'sun';
  off_anchor: 'sunrise' | 'sunset';
  off_offset: number;
}

interface RuleDraft {
  days: number[];
  onBinding: EdgeBinding;
  onTime: string;
  onOffset: string;
  offBinding: EdgeBinding;
  offTime: string;
  offOffset: string;
}

function bindingParts(binding: EdgeBinding): { mode: 0 | 1; anchor: 0 | 1 } {
  if (binding === 'time') return { mode: 0, anchor: 0 };
  return { mode: 1, anchor: binding === 'sunset' ? 1 : 0 };
}

function bindingOf(mode: number, anchor: number): EdgeBinding {
  if (mode !== 1) return 'time';
  return anchor === 1 ? 'sunset' : 'sunrise';
}

function clampOffset(value: string | number): number {
  const n = Math.round(Number(value) || 0);
  return Math.min(720, Math.max(-720, n));
}

function edgeMinutes(
  binding: EdgeBinding, time: string, offset: string,
  sun: { sunrise: number; sunset: number }
): number {
  const parts = bindingParts(binding);
  if (parts.mode === 0) return hhmmToMinutes(time);
  return (parts.anchor === 1 ? sun.sunset : sun.sunrise) + clampOffset(offset);
}

function draftFromRule(rule: RelayRule): RuleDraft {
  return {
    days: parseDays(rule.days),
    onBinding: bindingOf(rule.on_mode, rule.on_anchor),
    onTime: rule.on,
    onOffset: String(rule.on_offset),
    offBinding: bindingOf(rule.off_mode, rule.off_anchor),
    offTime: rule.off,
    offOffset: String(rule.off_offset)
  };
}

function draftParams(draft: RuleDraft): AddRuleParams {
  const on = bindingParts(draft.onBinding);
  const off = bindingParts(draft.offBinding);
  return {
    days: draft.days.join(','),
    on: on.mode === 1 ? '00:00' : draft.onTime,
    off: off.mode === 1 ? '00:00' : draft.offTime,
    on_mode: on.mode === 1 ? 'sun' : 'time',
    on_anchor: on.anchor === 1 ? 'sunset' : 'sunrise',
    on_offset: on.mode === 1 ? clampOffset(draft.onOffset) : 0,
    off_mode: off.mode === 1 ? 'sun' : 'time',
    off_anchor: off.anchor === 1 ? 'sunset' : 'sunrise',
    off_offset: off.mode === 1 ? clampOffset(draft.offOffset) : 0
  };
}

function ruleOnOff(rule: RelayRule, sun: { sunrise: number; sunset: number }): { on: string; off: string } {
  return {
    on: formatMinutes(edgeMinutes(bindingOf(rule.on_mode, rule.on_anchor), rule.on, String(rule.on_offset), sun)),
    off: formatMinutes(edgeMinutes(bindingOf(rule.off_mode, rule.off_anchor), rule.off, String(rule.off_offset), sun))
  };
}

function edgeLabel(mode: number, anchor: number, offset: number, time: string): string {
  if (mode !== 1) return `время ${time}`;
  return `${anchor === 1 ? 'закат' : 'восход'} ${offset >= 0 ? '+' : ''}${offset}`;
}

function loadExpanded(): Record<string, boolean> {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    return raw ? JSON.parse(raw) as Record<string, boolean> : {};
  } catch {
    return {};
  }
}

function DayChecks({ value, onChange }: { value: number[]; onChange: (next: number[]) => void }) {
  return (
    <div className="day-checks">
      {DAYS.map(day => (
        <button
          key={day.value}
          type="button"
          className={`day-check ${value.includes(day.value) ? 'on' : ''}`}
          onClick={() => onChange(value.includes(day.value)
            ? value.filter(item => item !== day.value)
            : [ ...value, day.value ].sort((a, b) => a - b))}
        >
          {day.label}
        </button>
      ))}
    </div>
  );
}

interface EdgeEditorProps {
  label: string;
  binding: EdgeBinding;
  time: string;
  offset: string;
  sun: { sunrise: number; sunset: number };
  onBinding: (value: EdgeBinding) => void;
  onTime: (value: string) => void;
  onOffset: (value: string) => void;
}

function EdgeEditor({
  label, binding, time, offset, sun, onBinding, onTime, onOffset
}: EdgeEditorProps) {
  const minutes = edgeMinutes(binding, time, offset, sun);
  return (
    <div className="schedule-edge">
      <b>{label}</b>
      <select
        className="input"
        value={binding}
        onChange={event => onBinding(event.target.value as EdgeBinding)}
      >
        <option value="time">статичное время</option>
        <option value="sunrise">восход</option>
        <option value="sunset">закат</option>
      </select>
      {binding === 'time' ? (
        <input className="input" type="time" value={time} onChange={event => onTime(event.target.value)} />
      ) : (
        <label className="edge-offset">
          <span>{Number(offset) >= 0 ? '+' : ''}</span>
          <input
            className="input narrow"
            type="number"
            min="-720"
            max="720"
            value={offset}
            onChange={event => onOffset(event.target.value)}
          />
          <span>мин</span>
        </label>
      )}
      <span className="muted small edge-preview">→ {formatMinutes(minutes)}</span>
    </div>
  );
}

interface HeadProps {
  ch: number;
  enabled: boolean;
  state?: RelayStateResponse | null;
  canControl: boolean;
  manualUntil: number;
  now: number;
  onEnable: (enabled: boolean) => Promise<void>;
  onToggle: (on: boolean) => Promise<void>;
}

function ChannelHead({ ch, enabled, state, canControl, manualUntil, now, onEnable, onToggle }: HeadProps) {
  const [busy, setBusy] = useState(false);
  const channel = state?.channels?.find(item => item.ch === ch);
  const isOn = !!channel?.on;

  async function run(action: () => Promise<void>) {
    setBusy(true);
    try {
      await action();
    } finally {
      setBusy(false);
    }
  }

  return (
    <div className="relay-channel">
      <span>Канал {ch}</span>
      <span className={`pill ${isOn ? 'ok' : 'off'}`}>{isOn ? 'включено' : 'выключено'}</span>
      {manualUntil > now && (
        <span className="pill warn" title="Ручной режим: график вернёт управление на ближайшей границе">
          ручной до {new Date(manualUntil * 1000).toLocaleTimeString('ru-RU', { hour: '2-digit', minute: '2-digit' })}
        </span>
      )}
      <label className="checkline switch">
        <input
          type="checkbox"
          checked={enabled}
          disabled={!canControl || busy}
          onChange={event => void run(() => onEnable(event.target.checked))}
        />
        по графику
      </label>
      <button
        className={`button ${isOn ? '' : 'primary'}`}
        disabled={!canControl || busy}
        onClick={() => void run(() => onToggle(!isOn))}
      >
        {busy ? '…' : isOn ? 'Выключить' : 'Включить'}
      </button>
    </div>
  );
}

interface ScheduleProps {
  rules: RelayRule[];
  canControl: boolean;
  sunrise: number;
  sunset: number;
  now: number;
  today: number;
  onAdd: (rule: AddRuleParams) => Promise<void>;
  onDelete: (rule: RelayRule, index: number) => Promise<void>;
  onApplyDays: (days: string) => Promise<void>;
  onUpdateRule: (rule: RelayRule, index: number, patch: TimelinePatch) => Promise<void>;
}

function ChannelSchedule({
  rules, canControl, sunrise, sunset, now, today, onAdd, onDelete, onApplyDays, onUpdateRule
}: ScheduleProps) {
  const [addDraft, setAddDraft] = useState<RuleDraft>({
    days: [ 1, 2, 3, 4, 5, 6, 7 ],
    onBinding: 'time',
    onTime: '08:00',
    onOffset: '0',
    offBinding: 'time',
    offTime: '20:00',
    offOffset: '0'
  });
  const [editing, setEditing] = useState<{ rule: RelayRule; index: number } | null>(null);
  const [editDraft, setEditDraft] = useState<RuleDraft | null>(null);
  const [busy, setBusy] = useState(false);

  const sun = { sunrise, sunset };
  const addPreview = {
    on: formatMinutes(edgeMinutes(addDraft.onBinding, addDraft.onTime, addDraft.onOffset, sun)),
    off: formatMinutes(edgeMinutes(addDraft.offBinding, addDraft.offTime, addDraft.offOffset, sun))
  };
  const editPreview = editDraft ? {
    on: formatMinutes(edgeMinutes(editDraft.onBinding, editDraft.onTime, editDraft.onOffset, sun)),
    off: formatMinutes(edgeMinutes(editDraft.offBinding, editDraft.offTime, editDraft.offOffset, sun))
  } : null;

  function openEditor(rule: RelayRule, index: number) {
    setEditing({ rule, index });
    setEditDraft(draftFromRule(rule));
  }

  async function saveEditor() {
    if (!editing || !editDraft || !editDraft.days.length) return;
    const params = draftParams(editDraft);
    await run(async () => {
      await onUpdateRule(editing.rule, editing.index, {
        days: params.days,
        on: params.on,
        off: params.off,
        onMode: params.on_mode === 'sun' ? 1 : 0,
        onAnchor: params.on_anchor === 'sunset' ? 1 : 0,
        onOffset: params.on_offset,
        offMode: params.off_mode === 'sun' ? 1 : 0,
        offAnchor: params.off_anchor === 'sunset' ? 1 : 0,
        offOffset: params.off_offset
      });
      setEditing(null);
      setEditDraft(null);
    });
  }

  function submit() {
    if (!addDraft.days.length) return;
    void run(() => onAdd(draftParams(addDraft)));
  }

  async function run(action: () => Promise<void>) {
    setBusy(true);
    try {
      await action();
    } finally {
      setBusy(false);
    }
  }

  return (
    <div className="channel-schedule">
      <DayTimeline
        intervals={rules.map((rule, index) => ({
          index,
          on: rule.on,
          off: rule.off,
          onMode: rule.on_mode,
          onAnchor: rule.on_anchor,
          onOffset: rule.on_offset,
          offMode: rule.off_mode,
          offAnchor: rule.off_anchor,
          offOffset: rule.off_offset,
          active: parseDays(rule.days).includes(today)
        }))}
        sunrise={sunrise}
        sunset={sunset}
        now={now}
        editable={canControl}
        onUpdate={(index, patch) => {
          const rule = rules[index];
          if (rule) void onUpdateRule(rule, index, patch);
        }}
      />

      <div className="schedule-rules">
        {rules.map((rule, index) => {
          const times = ruleOnOff(rule, { sunrise, sunset });
          return (
            <div
              className="schedule-rule"
              key={`${index}-${rule.days}-${rule.on_mode}-${rule.on_anchor}-${rule.on_offset}-${rule.off_mode}-${rule.off_anchor}-${rule.off_offset}`}
            >
              <span className="schedule-time">{times.on}–{times.off}</span>
              <span className="muted small">
                {daysLabel(rule.days)}
                {' · вкл: '}{edgeLabel(rule.on_mode, rule.on_anchor, rule.on_offset, rule.on)}
                {' · выкл: '}{edgeLabel(rule.off_mode, rule.off_anchor, rule.off_offset, rule.off)}
              </span>
              <div className="toolbar">
                <button
                  className="button tiny"
                  disabled={!canControl || busy}
                  onClick={() => openEditor(rule, index)}
                >
                  Настроить
                </button>
                <button
                  className="button tiny"
                  disabled={!canControl || busy}
                  onClick={() => void run(() => onApplyDays(rule.days))}
                  title="Применить эти дни ко всем интервалам канала"
                >
                  дни всем
                </button>
                <button
                  className="button tiny danger"
                  disabled={!canControl || busy}
                  onClick={() => void run(() => onDelete(rule, index))}
                >
                  Удалить
                </button>
              </div>
            </div>
          );
        })}
        {!rules.length && <p className="muted small">Интервалов нет.</p>}
      </div>

      {canControl && (
        <div className="schedule-add">
          <b className="schedule-add-title">Новый интервал</b>
          <DayChecks
            value={addDraft.days}
            onChange={days => setAddDraft({ ...addDraft, days })}
          />
          <div className="schedule-edges">
            <EdgeEditor
              label="Включение"
              binding={addDraft.onBinding}
              time={addDraft.onTime}
              offset={addDraft.onOffset}
              sun={sun}
              onBinding={value => setAddDraft({ ...addDraft, onBinding: value })}
              onTime={value => setAddDraft({ ...addDraft, onTime: value })}
              onOffset={value => setAddDraft({ ...addDraft, onOffset: value })}
            />
            <EdgeEditor
              label="Выключение"
              binding={addDraft.offBinding}
              time={addDraft.offTime}
              offset={addDraft.offOffset}
              sun={sun}
              onBinding={value => setAddDraft({ ...addDraft, offBinding: value })}
              onTime={value => setAddDraft({ ...addDraft, offTime: value })}
              onOffset={value => setAddDraft({ ...addDraft, offOffset: value })}
            />
          </div>
          <div className="schedule-preview muted small">
            сегодня: {addPreview.on}–{addPreview.off}
          </div>
          <div className="schedule-times add-row">
            <button className="button" disabled={busy || !addDraft.days.length} onClick={submit}>
              Добавить интервал
            </button>
          </div>
        </div>
      )}

      {editing && editDraft && (
        <Modal
          title={`Настроить интервал ${ruleOnOff(editing.rule, sun).on}–${ruleOnOff(editing.rule, sun).off}`}
          onClose={() => { setEditing(null); setEditDraft(null); }}
        >
          <DayChecks
            value={editDraft.days}
            onChange={days => setEditDraft({ ...editDraft, days })}
          />
          <div className="schedule-edges">
            <EdgeEditor
              label="Включение"
              binding={editDraft.onBinding}
              time={editDraft.onTime}
              offset={editDraft.onOffset}
              sun={sun}
              onBinding={value => setEditDraft({ ...editDraft, onBinding: value })}
              onTime={value => setEditDraft({ ...editDraft, onTime: value })}
              onOffset={value => setEditDraft({ ...editDraft, onOffset: value })}
            />
            <EdgeEditor
              label="Выключение"
              binding={editDraft.offBinding}
              time={editDraft.offTime}
              offset={editDraft.offOffset}
              sun={sun}
              onBinding={value => setEditDraft({ ...editDraft, offBinding: value })}
              onTime={value => setEditDraft({ ...editDraft, offTime: value })}
              onOffset={value => setEditDraft({ ...editDraft, offOffset: value })}
            />
          </div>
          {editPreview && (
            <div className="schedule-preview muted small">
              сегодня: {editPreview.on}–{editPreview.off}
            </div>
          )}
          <div className="row end">
            <button className="button" onClick={() => { setEditing(null); setEditDraft(null); }}>
              Отмена
            </button>
            <button
              className="button primary"
              disabled={busy || !editDraft.days.length}
              onClick={() => void saveEditor()}
            >
              Сохранить
            </button>
          </div>
        </Modal>
      )}
    </div>
  );
}

export default function RelaySection() {
  const [relays, setRelays] = useState<RelayUnit[]>([]);
  const [admin, setAdmin] = useState(false);
  const [states, setStates] = useState<Record<string, RelayStateResponse | null>>({});
  const [coords, setCoords] = useState({ lat: 44.1517, lon: 43.4731 });
  const [error, setError] = useState('');
  const [notice, setNotice] = useState('');
  const [form, setForm] = useState({ name: '', host: '192.168.10.172', port: '8080', channels: '1' });
  const [editing, setEditing] = useState<RelayUnit | null>(null);
  const [editForm, setEditForm] = useState({ name: '', host: '', port: '', channels: '' });
  const [now, setNow] = useState(minutesNow());
  const [nowSec, setNowSec] = useState(Math.floor(Date.now() / 1000));
  const [today] = useState(new Date().getDay() || 7);
  const [expanded, setExpanded] = useState<Record<string, boolean>>(loadExpanded);

  useEffect(() => {
    const timer = window.setInterval(() => {
      setNow(minutesNow());
      setNowSec(Math.floor(Date.now() / 1000));
    }, 30000);
    return () => window.clearInterval(timer);
  }, []);

  useEffect(() => {
    try {
      localStorage.setItem(STORAGE_KEY, JSON.stringify(expanded));
    } catch {
      // storage может быть недоступен
    }
  }, [expanded]);

  function toggleExpanded(id: string) {
    setExpanded(current => ({ ...current, [id]: !current[id] }));
  }

  async function load() {
    try {
      const result = await api.getRelays();
      setRelays(result.relays ?? []);
      setAdmin(!!result.admin);
      setError('');
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  usePolling(async () => {
    await load();
    try {
      const settings = await api.getSettings();
      setCoords({ lat: settings.lat, lon: settings.lon });
    } catch {
      // настройки не критичны
    }
  }, 15000);

  usePolling(async () => {
    if (!relays.length) return;
    const results = await Promise.allSettled(relays.map(unit => api.getRelayState(unit.id)));
    const next: Record<string, RelayStateResponse | null> = {};
    results.forEach((item, index) => {
      next[relays[index].id] = item.status === 'fulfilled' ? item.value : null;
    });
    setStates(next);
  }, 4000, relays.length > 0);

  const sun = useMemo(() => sunTimes(new Date(), coords.lat, coords.lon), [coords]);

  async function toggle(unit: RelayUnit, ch: number, on: boolean) {
    setError('');
    try {
      const state = await api.setRelay(unit.id, ch, on);
      setStates(current => ({ ...current, [unit.id]: state }));
      await load();
      setNotice(on
        ? 'Включено вручную — график вернёт управление на ближайшей границе расписания.'
        : 'Выключено вручную — график вернёт управление на ближайшей границе расписания.');
    } catch (err) {
      setError(err instanceof Error ? err.message : 'не удалось переключить');
    }
  }

  async function addRule(unit: RelayUnit, ch: number, rule: AddRuleParams) {
    try {
      await api.addRelayRule(unit.id, ch, rule);
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  async function deleteRule(unit: RelayUnit, rule: RelayRule, index: number) {
    try {
      await api.deleteRelayRule(unit.id, rule.ch, index);
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  async function setEnabled(unit: RelayUnit, ch: number, enabled: boolean) {
    try {
      await api.setRelayEnabled(unit.id, ch, enabled);
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  async function updateRule(unit: RelayUnit, rule: RelayRule, index: number, patch: TimelinePatch) {
    const onMode = patch.onMode ?? rule.on_mode;
    const offMode = patch.offMode ?? rule.off_mode;
    try {
      await api.updateRelayRule(unit.id, rule.ch, index, {
        days: patch.days ?? rule.days,
        on: patch.on ?? rule.on,
        off: patch.off ?? rule.off,
        on_mode: onMode === 1 ? 'sun' : 'time',
        on_anchor: (patch.onAnchor ?? rule.on_anchor) === 1 ? 'sunset' : 'sunrise',
        on_offset: patch.onOffset ?? rule.on_offset,
        off_mode: offMode === 1 ? 'sun' : 'time',
        off_anchor: (patch.offAnchor ?? rule.off_anchor) === 1 ? 'sunset' : 'sunrise',
        off_offset: patch.offOffset ?? rule.off_offset
      });
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  async function applyDays(unit: RelayUnit, ch: number, days: string) {
    try {
      const rules = unit.rules.filter(rule => rule.ch === ch);
      await api.clearRelayRules(unit.id, ch);
      for (const rule of rules) {
        await api.addRelayRule(unit.id, ch, {
          days,
          on: rule.on,
          off: rule.off,
          on_mode: rule.on_mode === 1 ? 'sun' : 'time',
          on_anchor: rule.on_anchor === 1 ? 'sunset' : 'sunrise',
          on_offset: rule.on_offset,
          off_mode: rule.off_mode === 1 ? 'sun' : 'time',
          off_anchor: rule.off_anchor === 1 ? 'sunset' : 'sunrise',
          off_offset: rule.off_offset
        });
      }
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  async function create() {
    if (!form.name.trim() || !form.host.trim()) {
      setError('Укажите имя и IP');
      return;
    }
    try {
      await api.createRelay(form.name.trim(), form.host.trim(),
        Number(form.port) || 80, Number(form.channels) || 1);
      setForm({ name: '', host: '192.168.10.172', port: '8080', channels: '1' });
      setNotice('Реле добавлено');
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  function openEdit(unit: RelayUnit) {
    setEditing(unit);
    setEditForm({
      name: unit.name,
      host: unit.host,
      port: String(unit.port),
      channels: String(unit.channels)
    });
  }

  async function saveEdit() {
    if (!editing) return;
    try {
      await api.updateRelay(editing.id, {
        name: editForm.name.trim(),
        host: editForm.host.trim(),
        port: Number(editForm.port) || 80,
        channels: Number(editForm.channels) || 1
      });
      setEditing(null);
      setNotice('Сохранено');
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  async function remove(unit: RelayUnit) {
    if (!window.confirm(`Удалить «${unit.name}»?`)) return;
    try {
      await api.deleteRelay(unit.id);
      setNotice('Реле удалено');
      await load();
    } catch (err) {
      setError(err instanceof Error ? err.message : 'ошибка');
    }
  }

  return (
    <section className="section">
      <div className="section-head">
        <div>
          <h2>Реле</h2>
          <p className="muted">Платы с реле: управление, график и световой день</p>
          <p className="muted small">
            Ручное включение/выключение действует до ближайшей границы графика
            (включения или выключения), затем управление возвращается расписанию.
          </p>
        </div>
        <button className="button" onClick={() => void load()}>Обновить</button>
      </div>

      {error && <div className="alert error">{error}</div>}
      {notice && <div className="alert ok">{notice}</div>}

      {!relays.length && <div className="card"><p className="muted">Пока нет ни одного реле.</p></div>}

      {relays.map(unit => {
        const state = states[unit.id];
        const online = !!state;
        const open = expanded[unit.id] ?? false;
        return (
          <div className="card relay-card" key={unit.id}>
            <div className="relay-head">
              <div>
                <b>{unit.name}</b>
                <div className="muted small">
                  {unit.host}:{unit.port} · каналов: {unit.channels} · интервалов: {unit.rules.length}
                </div>
              </div>
              <div className="toolbar">
                <span className={`pill ${online ? 'ok' : 'off'}`}>{online ? 'онлайн' : 'нет связи'}</span>
                {unit.can_control && (
                  <button
                    className="button tiny relay-toggle"
                    aria-expanded={open}
                    onClick={() => toggleExpanded(unit.id)}
                  >
                    <span className={`chevron ${open ? 'open' : ''}`}>▸</span>
                    {open ? 'Скрыть настройки' : 'Настройки'}
                  </button>
                )}
                {admin && (
                  <>
                    <button className="button tiny" onClick={() => openEdit(unit)}>Изменить</button>
                    <button className="button tiny danger" onClick={() => void remove(unit)}>Удалить</button>
                  </>
                )}
              </div>
            </div>

            <div className="relay-channels">
              {Array.from({ length: unit.channels }, (_, index) => index + 1).map(ch => (
                <ChannelHead
                  key={`${unit.id}:${ch}`}
                  ch={ch}
                  enabled={unit.schedules?.find(item => item.ch === ch)?.enabled ?? true}
                  state={state}
                  canControl={unit.can_control}
                  manualUntil={unit.manual?.find(item => item.ch === ch)?.until ?? 0}
                  now={nowSec}
                  onEnable={value => setEnabled(unit, ch, value)}
                  onToggle={value => toggle(unit, ch, value)}
                />
              ))}
            </div>

            {open && (
              <div className="relay-settings">
                {Array.from({ length: unit.channels }, (_, index) => index + 1).map(ch => (
                  <div className="relay-settings-block" key={`${unit.id}:${ch}:schedule`}>
                    <div className="schedule-head">
                      <b>Канал {ch} — график</b>
                      <span className="muted small">
                        {unit.rules.filter(rule => rule.ch === ch).length} интервал(ов)
                      </span>
                    </div>
                    <ChannelSchedule
                      rules={unit.rules.filter(rule => rule.ch === ch)}
                      canControl={unit.can_control}
                      sunrise={sun.sunrise}
                      sunset={sun.sunset}
                      now={now}
                      today={today}
                      onAdd={rule => addRule(unit, ch, rule)}
                      onDelete={(rule, index) => deleteRule(unit, rule, index)}
                      onApplyDays={days => applyDays(unit, ch, days)}
                      onUpdateRule={(rule, index, patch) => updateRule(unit, rule, index, patch)}
                    />
                  </div>
                ))}
              </div>
            )}
          </div>
        );
      })}

      {admin && (
        <div className="card">
          <h3>Добавить реле</h3>
          <div className="row">
            <input className="input" placeholder="имя" value={form.name}
              onChange={event => setForm({ ...form, name: event.target.value })} />
            <input className="input" placeholder="IP" value={form.host}
              onChange={event => setForm({ ...form, host: event.target.value })} />
            <input className="input narrow" placeholder="порт" value={form.port}
              onChange={event => setForm({ ...form, port: event.target.value })} />
            <input className="input narrow" placeholder="каналов" value={form.channels}
              onChange={event => setForm({ ...form, channels: event.target.value })} />
            <button className="button primary" onClick={() => void create()}>Добавить</button>
          </div>
        </div>
      )}

      {editing && (
        <Modal title={`Изменить «${editing.name}»`} onClose={() => setEditing(null)}>
          <div className="row">
            <input className="input" placeholder="имя" value={editForm.name}
              onChange={event => setEditForm({ ...editForm, name: event.target.value })} />
            <input className="input" placeholder="IP" value={editForm.host}
              onChange={event => setEditForm({ ...editForm, host: event.target.value })} />
            <input className="input narrow" placeholder="порт" value={editForm.port}
              onChange={event => setEditForm({ ...editForm, port: event.target.value })} />
            <input className="input narrow" placeholder="каналов" value={editForm.channels}
              onChange={event => setEditForm({ ...editForm, channels: event.target.value })} />
          </div>
          <div className="row end">
            <button className="button" onClick={() => setEditing(null)}>Отмена</button>
            <button className="button primary" onClick={() => void saveEdit()}>Сохранить</button>
          </div>
        </Modal>
      )}
    </section>
  );
}
