import type { Permission } from '../api/types';

export const PERMISSIONS: Array<{ value: Permission; label: string }> = [
  { value: 'config_read', label: 'чтение конфига' },
  { value: 'config_write', label: 'запись конфига' },
  { value: 'light', label: 'свет' },
  { value: 'water', label: 'станция: мониторинг' },
  { value: 'water_control', label: 'станция: управление' },
  { value: 'devices', label: 'устройства' },
  { value: 'wake', label: 'Wake-on-LAN' },
  { value: 'relays', label: 'реестр реле' },
  { value: 'settings', label: 'настройки (световой день, калибровка)' },
  { value: 'telemetry', label: 'телеметрия устройства (батарея)' }
];

interface PermissionChecksProps {
  value: string[];
  onChange: (next: string[]) => void;
}

export default function PermissionChecks({ value, onChange }: PermissionChecksProps) {
  function toggle(permission: Permission) {
    if (value.includes(permission)) {
      onChange(value.filter(item => item !== permission));
    } else {
      onChange([...value, permission]);
    }
  }

  return (
    <div className="perm-grid">
      {PERMISSIONS.map(permission => (
        <label key={permission.value} className="checkline">
          <input
            type="checkbox"
            checked={value.includes(permission.value)}
            onChange={() => toggle(permission.value)}
          />
          {permission.label}
        </label>
      ))}
    </div>
  );
}
