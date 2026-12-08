import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  Chart as ChartJS, BarElement, LineElement, PointElement, LinearScale, Tooltip
} from 'chart.js';
import zoomPlugin from 'chartjs-plugin-zoom';
import { Bar, Line } from 'react-chartjs-2';
import type { UsagePoint } from '../api/types';

ChartJS.register(BarElement, LineElement, PointElement, LinearScale, Tooltip, zoomPlugin);

interface UsageChartProps {
  points: UsagePoint[];
  mode: 'rate' | 'total';
  type: 'bar' | 'line';
  range: '1h' | '24h' | '7d';
  height?: number;
}

const RANGE_MS: Record<UsageChartProps['range'], number> = {
  '1h': 60 * 60 * 1000,
  '24h': 24 * 60 * 60 * 1000,
  '7d': 7 * 24 * 60 * 60 * 1000
};

function cyclesWord(n: number): string {
  const mod10 = n % 10;
  const mod100 = n % 100;
  if (mod10 === 1 && mod100 !== 11) return 'цикл';
  if (mod10 >= 2 && mod10 <= 4 && (mod100 < 10 || mod100 >= 20)) return 'цикла';
  return 'циклов';
}

export default function UsageChart({ points, mode, type, range, height = 190 }: UsageChartProps) {
  const ref = useRef<ChartJS<'bar' | 'line', { x: number; y: number; c: number }[], number> | null>(null);
  const dataRef = useRef<unknown>(null);
  const optionsRef = useRef<unknown>(null);
  const resetting = useRef(false);
  const [frozen, setFrozen] = useState<{ data: unknown; options: unknown } | null>(null);

  const freeze = useCallback(() => {
    if (!resetting.current && dataRef.current && optionsRef.current) {
      setFrozen(prev => prev ?? { data: dataRef.current, options: optionsRef.current });
    }
  }, []);

  const { xMin, xMax } = useMemo(() => {
    const max = Date.now();
    if (range === '7d') {
      const start = new Date(max);
      start.setHours(0, 0, 0, 0);
      start.setDate(start.getDate() - 6);
      return { xMin: start.getTime(), xMax: max };
    }
    return { xMin: max - RANGE_MS[range], xMax: max };
  }, [range, points]);

  const rows = useMemo(() => {
    if (range === '7d') {
      const byDay = new Map<number, { liters: number; cycles: number }>();
      for (const point of points) {
        const day = new Date(point.t * 1000);
        day.setHours(0, 0, 0, 0);
        const key = day.getTime();
        const acc = byDay.get(key) ?? { liters: 0, cycles: 0 };
        acc.liters += point.l;
        acc.cycles += point.c;
        byDay.set(key, acc);
      }
      let sum = 0;
      return [...byDay.entries()]
        .sort((a, b) => a[0] - b[0])
        .map(([x, value]) => {
          sum += value.liters;
          return {
            x,
            y: mode === 'total' ? Math.round(sum * 100) / 100 : Math.round(value.liters * 100) / 100,
            c: value.cycles
          };
        });
    }

    let sum = 0;
    return points.map(point => {
      sum += point.l;
      return {
        x: point.t * 1000,
        y: mode === 'total' ? Math.round(sum * 100) / 100 : Math.round(point.l * 100) / 100,
        c: point.c
      };
    });
  }, [points, mode, range]);

  const data = useMemo(() => {
    const dataset = {
      label: mode === 'total' ? 'Накоплено' : 'Расход',
      backgroundColor: 'rgba(76, 194, 255, .45)',
      borderColor: '#4cc2ff',
      borderWidth: type === 'line' ? 1.8 : 0,
      borderRadius: 3,
      maxBarThickness: 18,
      pointRadius: type === 'line' ? 2 : 0,
      pointHoverRadius: 3,
      tension: 0,
      spanGaps: false
    };

    if (range === '1h' && type === 'line' && mode === 'rate') {
      const segments: Array<typeof rows> = [];
      let segment: typeof rows = [];
      let prevX = 0;
      for (const row of rows) {
        if (prevX > 0 && row.x - prevX > 90_000) {
          if (segment.length) segments.push(segment);
          segment = [];
        }
        segment.push(row);
        prevX = row.x;
      }
      if (segment.length) segments.push(segment);
      return { datasets: segments.map(part => ({ ...dataset, data: part })) };
    }

    return { datasets: [{ ...dataset, data: rows }] };
  }, [rows, mode, type, range]);

  const options = useMemo(() => ({
    responsive: true,
    maintainAspectRatio: false,
    animation: false as const,
    parsing: false,
    plugins: {
      legend: { display: false },
      tooltip: {
        backgroundColor: 'rgba(16,22,30,.97)',
        borderColor: '#2a3441',
        borderWidth: 1,
        callbacks: {
          title: (items: Array<{ parsed: { x: number } }>) => {
            const ts = items[0]?.parsed.x;
            if (!ts) return '';
            const date = new Date(ts);
            return range === '7d'
              ? date.toLocaleDateString('ru-RU', { day: '2-digit', month: '2-digit' })
              : date.toLocaleString('ru-RU', {
                  day: '2-digit', month: '2-digit', hour: '2-digit', minute: '2-digit'
                });
          },
          label: (item: { parsed: { y: number } }) => `${Number(item.parsed.y).toFixed(2)} л`,
          afterLabel: (item: { raw?: unknown }) => {
            const cycles = (item.raw as { c?: number } | undefined)?.c ?? 0;
            return `${cycles} ${cyclesWord(cycles)}`;
          }
        }
      },
      zoom: {
        pan: { enabled: true, mode: 'x', onPan: freeze },
        zoom: {
          wheel: { enabled: true, speed: 0.08 },
          pinch: { enabled: true },
          mode: 'x',
          onZoom: freeze
        },
        limits: { x: { min: xMin, max: xMax } }
      }
    },
    scales: {
      x: {
        type: 'linear' as const,
        min: xMin,
        max: xMax,
        grid: { color: 'rgba(255,255,255,0.06)' },
        border: { color: '#2a3441' },
        afterBuildTicks: (axis: {
          min: number;
          max: number;
          ticks: Array<{ value: number }>;
        }) => {
          const span = axis.max - axis.min;
          const step = span <= 10 * 60e3 ? 60e3
            : span <= 30 * 60e3 ? 5 * 60e3
            : span <= 2 * 3600e3 ? 10 * 60e3
            : span <= 36 * 3600e3 ? 4 * 3600e3
            : 24 * 3600e3;
          const offset = step >= 24 * 3600e3 ? new Date().getTimezoneOffset() * 60000 : 0;
          const ticks: Array<{ value: number }> = [];
          for (let value = Math.ceil((axis.min - offset) / step) * step + offset;
               value <= axis.max; value += step) {
            ticks.push({ value });
          }
          const last = ticks[ticks.length - 1];
          if (last && axis.max - last.value > step * 0.5) {
            ticks.push({ value: axis.max });
          }
          axis.ticks = ticks;
        },
        ticks: {
          color: '#8b98a9',
          font: { size: 10 },
          callback: (value: number | string) => {
            const ts = Number(value);
            if (!ts) return '';
            const date = new Date(ts);
            return range === '7d'
              ? date.toLocaleDateString('ru-RU', { day: '2-digit', month: '2-digit' })
              : date.toLocaleTimeString('ru-RU', { hour: '2-digit', minute: '2-digit' });
          }
        }
      },
      y: {
        beginAtZero: true,
        grid: { color: 'rgba(255,255,255,0.06)' },
        border: { color: '#2a3441' },
        ticks: { color: '#8b98a9', font: { size: 10 }, maxTicksLimit: 4 }
      }
    }
  }), [points, range, xMin, xMax, freeze]);

  useEffect(() => {
    dataRef.current = data;
    optionsRef.current = options;
  });

  useEffect(() => {
    setFrozen(null);
  }, [range, mode, type]);

  function resetZoom() {
    resetting.current = true;
    setFrozen(null);
    (ref.current as unknown as { resetZoom?: () => void } | null)?.resetZoom?.();
    resetting.current = false;
  }

  const shownData = (frozen ? frozen.data : data) as typeof data;
  const shownOptions = (frozen ? frozen.options : options) as typeof options;
  const common = { ref: ref as never, data: shownData as never, options: shownOptions as never };

  return (
    <div className="chart-wrap" style={{ height }}>
      {type === 'bar' ? <Bar {...common} /> : <Line {...common} />}
      <button
        type="button"
        className="chart-reset"
        onClick={resetZoom}
        title="Сбросить масштаб и вернуть обновление данных"
      >
        Сброс
      </button>
    </div>
  );
}
