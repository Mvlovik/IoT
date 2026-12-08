import { useEffect, useRef, useState } from 'react';
import type { NavGroup, SectionId } from '../navigation';

interface SidebarProps {
  groups: NavGroup[];
  active: SectionId;
  onSelect: (id: SectionId) => void;
}

const STORAGE_KEY = 'iot.nav.groups';

function initialExpanded(groups: NavGroup[]): Record<string, boolean> {
  const defaults = Object.fromEntries(groups.map(group => [ group.id, true ]));
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (!raw) return defaults;
    const parsed = JSON.parse(raw) as Record<string, unknown>;
    for (const group of groups) {
      if (typeof parsed[group.id] === 'boolean') defaults[group.id] = parsed[group.id] as boolean;
    }
  } catch {
    // ignore corrupted storage
  }
  return defaults;
}

export default function Sidebar({ groups, active, onSelect }: SidebarProps) {
  const [expanded, setExpanded] = useState<Record<string, boolean>>(() => initialExpanded(groups));
  const lastActive = useRef<SectionId | null>(null);

  useEffect(() => {
    if (lastActive.current === active) return;
    lastActive.current = active;
    const group = groups.find(item => item.items.some(child => child.id === active));
    if (group) {
      setExpanded(current => current[group.id] ? current : { ...current, [group.id]: true });
    }
  }, [active, groups]);

  useEffect(() => {
    try {
      localStorage.setItem(STORAGE_KEY, JSON.stringify(expanded));
    } catch {
      // ignore storage errors
    }
  }, [expanded]);

  function toggle(id: string) {
    setExpanded(current => ({ ...current, [id]: !current[id] }));
  }

  return (
    <nav className="nav">
      {groups.map(group => {
        const open = expanded[group.id] !== false;
        return (
          <div className="nav-group" key={group.id}>
            <button
              type="button"
              className="nav-group-head"
              aria-expanded={open}
              onClick={() => toggle(group.id)}
            >
              <span className={`chevron ${open ? 'open' : ''}`}>▸</span>
              <span>{group.label}</span>
            </button>
            {open && (
              <div className="nav-group-items">
                {group.items.map(item => (
                  <button
                    key={item.id}
                    type="button"
                    className={`nav-item ${item.id === active ? 'active' : ''}`}
                    onClick={() => onSelect(item.id)}
                  >
                    {item.label}
                  </button>
                ))}
              </div>
            )}
          </div>
        );
      })}
    </nav>
  );
}
