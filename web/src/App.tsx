import { lazy, Suspense, useEffect, useState } from 'react';
import Login from './components/Login';
import Sidebar from './components/Sidebar';
import { useAuth } from './auth/AuthContext';
import { hashFor, isItemVisible, NAV_GROUPS, sectionFromHash } from './navigation';
import type { SectionId } from './navigation';

const OverviewSection = lazy(() => import('./sections/OverviewSection'));
const LightSection = lazy(() => import('./sections/LightSection'));
const DevicesSection = lazy(() => import('./sections/DevicesSection'));
const KeysSection = lazy(() => import('./sections/KeysSection'));
const DirtEsp32Page = lazy(() => import('./sections/DirtEsp32Page'));
const WaterSection = lazy(() => import('./sections/WaterSection'));
const RelaySection = lazy(() => import('./sections/RelaySection'));
const SettingsSection = lazy(() => import('./sections/SettingsSection'));

export default function App() {
  const { identity, loading, can, canAny, logout } = useAuth();
  const [active, setActive] = useState<SectionId | null>(() => sectionFromHash(window.location.hash));

  const visibleGroups = NAV_GROUPS
    .map(group => ({
      ...group,
      items: group.items.filter(item => isItemVisible(item, canAny, identity?.perms ?? ''))
    }))
    .filter(group => group.items.length > 0);
  const allItems = visibleGroups.flatMap(group => group.items);
  const canReadConfig = canAny('config_read', 'config_write');
  const preferred: SectionId = visibleGroups[0]?.items[0]?.id ?? 'overview';

  const current = (active && allItems.some(item => item.id === active)) ? active : preferred;

  useEffect(() => {
    if (!identity) return;
    if (current !== active) setActive(current);
  }, [current, active, identity]);

  useEffect(() => {
    if (!identity) return;
    const next = `#${hashFor(current)}`;
    if (window.location.hash !== next) {
      window.history.replaceState(null, '', next);
    }
  }, [current, identity]);

  useEffect(() => {
    if (!identity) return;
    const onHash = () => {
      const next = sectionFromHash(window.location.hash);
      if (next && allItems.some(item => item.id === next)) {
        setActive(next);
      }
    };
    window.addEventListener('hashchange', onHash);
    return () => window.removeEventListener('hashchange', onHash);
  }, [allItems.map(item => item.id).join(','), identity]);

  if (loading) {
    return <div className="splash">Загрузка…</div>;
  }

  if (!identity) {
    return <Login />;
  }

  if (!allItems.length) {
    return (
      <div className="empty-state">
        <h1>IoT</h1>
        <p>У ключа нет ни одного права. Обратитесь к администратору.</p>
        <button className="button" onClick={logout}>Выйти</button>
      </div>
    );
  }

  function content() {
    switch (current) {
      case 'overview':
        return <OverviewSection />;
      case 'keys':
        return <KeysSection />;
      case 'light':
        return <LightSection />;
      case 'devices':
        return <DevicesSection />;
      case 'water':
        return <WaterSection />;
      case 'relays':
        return <RelaySection />;
      case 'settings':
        return <SettingsSection />;
      case 'dirt':
        return (
          <DirtEsp32Page
            canReadConfig={canReadConfig}
            canWriteConfig={can('config_write')}
            canLog={canAny('config_read', 'config_write')}
          />
        );
    }
  }

  return (
    <div className="app">
      <header className="topbar">
        <div className="brand">IoT</div>
        <div className="identity">
          <span>{identity.name}</span>
          <span className="muted">{identity.role}</span>
        </div>
        <button className="button subtle" onClick={logout}>Выйти</button>
      </header>

      <div className="shell">
        <Sidebar
          groups={visibleGroups}
          active={current}
          onSelect={id => {
            setActive(id);
            window.location.hash = hashFor(id);
          }}
        />

        <main className="content">
          <Suspense fallback={<div className="loading">Загрузка раздела…</div>}>
            {content()}
          </Suspense>
        </main>
      </div>
    </div>
  );
}
