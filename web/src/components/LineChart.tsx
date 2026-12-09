import { useCallback, useEffect, useMemo, useRef, useState } from 'react';
import {
  Chart as ChartJS, LineElement, PointElement, LinearScale, Tooltip, Legend
} from 'chart.js';
import type { ChartOptions } from 'chart.js';
import zoomPlugin from 'chartjs-plugin-zoom';
import { Line } from 'react-chartjs-2';
import type { WaterPoint } from '../api/types';

ChartJS.register(LineElement, PointElement, LinearScale, Tooltip, Legend, zoomPlugin);

export interface ChartSeries {
  label: string;
  color: string;
  get: (point: WaterPoint) => number;
  dashed?: boolean;
}

interface LineChartProps {
  points: WaterPoint[];
  series: ChartSeries[];
  height?: number;
  unit?: string;
  zeroBased?: boolean;
  seconds?: boolean;
  xScale?: 'time' | 'index';
  viewKey?: string | number;
}

interface Row {
  x: number;
  y: number | null;
}

export default function LineChart({
  points, series, height = 170, unit = '', zeroBased = false, seconds = false, xScale,
  viewKey
}: LineChartProps) {
  const chartRef = useRef<ChartJS<'line', Row[], number> | null>(null);
  const dataRef = useRef<unknown>(null);
  const optionsRef = useRef<unknown>(null);
  const resetting = useRef(false);
  const [frozen, setFrozen] = useState<{ data: unknown; options: unknown } | null>(null);

  const freeze = useCallback(() => {
    if (!resetting.current && dataRef.current && optionsRef.current) {
      setFrozen(prev => prev ?? { data: dataRef.current, options: optionsRef.current });
    }
  }, []);

  const uniqueTime = points.length > 1 &&
    points.every((point, index) => index === 0 || point[0] > points[index - 1][0]);
  const byIndex = xScale ? xScale === 'index' : !uniqueTime;

  const xOf = (index: number) =>
    byIndex ? index : points[index][0] * 1000;

  const { xMin, xMax, breakGap } = useMemo(() => {
    let min = points.length ? xOf(0) : 0;
    let max = points.length ? xOf(points.length - 1) : 1;
    if (min === max) max = min + 1;

    let gap = Infinity;
    if (!byIndex && points.length > 2) {
      const deltas: number[] = [];
      for (let i = 1; i < points.length; i++) {
        const dt = points[i][0] - points[i - 1][0];
        if (dt > 0) deltas.push(dt);
      }
      deltas.sort((a, b) => a - b);
      const median = deltas[Math.floor(deltas.length / 2)] ?? 0;
      if (median > 0) gap = Math.max(median * 3, 60);
    }
    return { xMin: min, xMax: max, breakGap: gap };
  }, [points, byIndex]);

  function formatTs(value: number): string {
    let ts: number | undefined;
    if (byIndex) {
      const index = Math.round(value);
      if (index < 0 || index >= points.length) return '';
      ts = points[index][0];
    } else {
      ts = Math.round(value / 1000);
    }
    if (!ts) return '';
    return new Date(ts * 1000).toLocaleTimeString('ru-RU', seconds
      ? { hour: '2-digit', minute: '2-digit', second: '2-digit' }
      : { hour: '2-digit', minute: '2-digit' });
  }

  const data = useMemo(() => ({
    datasets: series.map(line => {
      const rows: Row[] = [];
      for (let i = 0; i < points.length; i++) {
        const value = line.get(points[i]);
        if (i > 0 && !byIndex && points[i][0] - points[i - 1][0] > breakGap) {
          rows.push({ x: xOf(i), y: null });
        }
        rows.push({ x: xOf(i), y: Number.isFinite(value) ? value : null });
      }
      return {
        label: line.label,
        data: rows,
        borderColor: line.color,
        backgroundColor: `${line.color}22`,
        borderWidth: 1.6,
        borderDash: line.dashed ? [4, 3] : undefined,
        pointRadius: 0,
        pointHoverRadius: 3,
        pointHitRadius: 12,
        tension: 0,
        spanGaps: false
      };
    })
  }), [points, series, byIndex, breakGap]);

  const options = useMemo<ChartOptions<'line'>>(() => ({
    responsive: true,
    maintainAspectRatio: false,
    animation: false,
    parsing: false,
    normalized: true,
    interaction: { mode: 'nearest', axis: 'x', intersect: false },
    plugins: {
      legend: {
        display: series.length > 1,
        labels: { color: '#8b98a9', boxWidth: 9, boxHeight: 3, font: { size: 10 } }
      },
      tooltip: {
        backgroundColor: 'rgba(16,22,30,.97)',
        borderColor: '#2a3441',
        borderWidth: 1,
        titleColor: '#e6edf3',
        bodyColor: '#e6edf3',
        displayColors: true,
        callbacks: {
          title: items => {
            const x = items[0]?.parsed.x;
            return x == null ? '' : formatTs(x);
          },
          label: item => {
            const value = item.parsed.y;
            const text = Number.isFinite(value)
              ? Number(value).toFixed(unit === 'A' ? 3 : 2)
              : '—';
            return `${item.dataset.label}: ${text}${unit ? ` ${unit}` : ''}`;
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
        type: 'linear',
        min: xMin,
        max: xMax,
        grid: { color: 'rgba(255,255,255,0.06)' },
        border: { color: '#2a3441' },
        ticks: {
          color: '#8b98a9',
          font: { size: 10 },
          maxTicksLimit: 6,
          callback: value => formatTs(Number(value))
        }
      },
      y: {
        beginAtZero: zeroBased,
        grid: { color: 'rgba(255,255,255,0.06)' },
        border: { color: '#2a3441' },
        ticks: { color: '#8b98a9', font: { size: 10 }, maxTicksLimit: 4 }
      }
    }
  }), [series.length, unit, zeroBased, seconds, xMin, xMax, byIndex, points, breakGap, freeze]);

  useEffect(() => {
    dataRef.current = data;
    optionsRef.current = options;
  });

  useEffect(() => {
    setFrozen(null);
  }, [viewKey, series.length, unit, zeroBased, seconds, xScale]);

  function resetZoom() {
    resetting.current = true;
    setFrozen(null);
    (chartRef.current as unknown as { resetZoom?: () => void } | null)?.resetZoom?.();
    resetting.current = false;
  }

  const shownData = (frozen ? frozen.data : data) as typeof data;
  const shownOptions = (frozen ? frozen.options : options) as typeof options;

  return (
    <div className="chart-wrap" style={{ height }}>
      <Line ref={chartRef} data={shownData as never} options={shownOptions as never} />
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
