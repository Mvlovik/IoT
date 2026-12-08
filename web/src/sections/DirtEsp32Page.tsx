import { useEffect, useState } from 'react';
import { api } from '../api/client';
import BatteryCard from '../components/BatteryCard';
import { usePolling } from '../hooks/usePolling';
import ConfigPanel from '../panels/ConfigPanel';
import LogPanel from '../panels/LogPanel';
import type { BatteryResponse } from '../api/types';

type Tab = 'config' | 'log';

interface Props {
  canReadConfig: boolean;
  canWriteConfig: boolean;
  canLog: boolean;
}

export default function DirtEsp32Page({ canReadConfig, canWriteConfig, canLog }: Props) {
  const [tab, setTab] = useState<Tab>(canReadConfig ? 'config' : 'log');
  const [battery, setBattery] = useState<BatteryResponse | null>(null);
  const [batteryError, setBatteryError] = useState('');

  usePolling(async () => {
    try {
      const result = await api.getBattery();
      setBattery(result);
      setBatteryError('');
    } catch (error) {
      setBatteryError(error instanceof Error ? error.message : 'не удалось получить данные');
    }
  }, 30000, canReadConfig);

  useEffect(() => {
    if (tab === 'config' && !canReadConfig) setTab(canLog ? 'log' : 'config');
    if (tab === 'log' && !canLog) setTab(canReadConfig ? 'config' : 'log');
  }, [tab, canReadConfig, canLog]);

  const tabs: Array<{ id: Tab; label: string; visible: boolean }> = [
    { id: 'config', label: 'Конфиг', visible: canReadConfig },
    { id: 'log', label: 'Журнал', visible: canLog }
  ];
  const visibleTabs = tabs.filter(item => item.visible);

  if (!visibleTabs.length) {
    return <div className="alert warn">Нет доступа к конфигу и журналу.</div>;
  }

  return (
    <section className="section">
      <div className="section-head">
        <div>
          <h2>DIRT_ESP32</h2>
          <p className="muted">Конфигурация и журнал обращений ESP32-C5</p>
        </div>
      </div>

      {canReadConfig && <BatteryCard data={battery} error={batteryError} />}

      <div className="tabs" role="tablist">
        {visibleTabs.map(item => (
          <button
            key={item.id}
            type="button"
            role="tab"
            aria-selected={tab === item.id}
            className={`tab ${tab === item.id ? 'active' : ''}`}
            onClick={() => setTab(item.id)}
          >
            {item.label}
          </button>
        ))}
      </div>

      {tab === 'config' && canReadConfig && <ConfigPanel canWrite={canWriteConfig} />}
      {tab === 'log' && canLog && <LogPanel />}
    </section>
  );
}
