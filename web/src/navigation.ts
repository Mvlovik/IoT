import type { Permission } from './api/types';

export type SectionId = 'overview' | 'keys' | 'settings' | 'light' | 'dirt' | 'water' | 'relays' | 'devices';

export interface NavItem {
  id: SectionId;
  label: string;
  /** Пустой список — пункт доступен любому авторизованному ключу. */
  permissions: Permission[];
}

export interface NavGroup {
  id: string;
  label: string;
  items: NavItem[];
}

export const NAV_GROUPS: NavGroup[] = [
  {
    id: 'system',
    label: 'Система',
    items: [
      { id: 'overview', label: 'Обзор', permissions: [] },
      { id: 'keys', label: 'Ключи', permissions: [ 'admin' ] },
      { id: 'settings', label: 'Настройки', permissions: [ 'settings' ] }
    ]
  },
  {
    id: 'iot',
    label: 'IoT',
    items: [
      { id: 'water', label: 'Водяная станция', permissions: [ 'water' ] },
      { id: 'relays', label: 'Реле', permissions: [ 'relays' ] },
      { id: 'light', label: 'Свет (подсветка)', permissions: [ 'light' ] },
      { id: 'dirt', label: 'DIRT_ESP32', permissions: [ 'config_read', 'config_write' ] }
    ]
  },
  {
    id: 'router',
    label: 'Роутер',
    items: [
      { id: 'devices', label: 'Устройства', permissions: [ 'devices' ] }
    ]
  }
];

export function hashFor(id: SectionId): string {
  return id === 'dirt' ? 'dirt-esp32' : id;
}

export function sectionFromHash(hash: string): SectionId | null {
  const value = hash.replace(/^#/, '');
  if (value === 'config' || value === 'log' || value === 'dirt-esp32' || value === 'dirt') return 'dirt';
  if (value === 'keys' || value === 'light' || value === 'devices' ||
      value === 'water' || value === 'overview' || value === 'relays' ||
      value === 'settings') return value;
  return null;
}

export function isItemVisible(
  item: NavItem,
  canAny: (...permissions: Permission[]) => boolean,
  perms: string
): boolean {
  // пункт «Relay Unit» доступен и по динамическим правам relay_<id>
  if (item.id === 'relays') {
    return canAny('relays') || perms.split(',').some(p => p.trim().startsWith('relay_'));
  }
  return item.permissions.length === 0 || canAny(...item.permissions);
}
