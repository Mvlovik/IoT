import { useEffect, useRef, useState } from 'react';
import { formatMinutes, hhmmToMinutes, intervalBlocks } from '../lib/sun';

export interface TimelineInterval {
  index: number;
  on: string;
  off: string;
  active: boolean;
  onMode: number;   // 0 = время, 1 = солнце
  onAnchor: number; // 0 = восход, 1 = закат
  onOffset: number;
  offMode: number;
  offAnchor: number;
  offOffset: number;
}

export interface TimelinePatch {
  days?: string;
  on?: string;
  off?: string;
  onMode?: number;
  onAnchor?: number;
  onOffset?: number;
  offMode?: number;
  offAnchor?: number;
  offOffset?: number;
}

interface DayTimelineProps {
  intervals: TimelineInterval[];
  sunrise: number;
  sunset: number;
  now: number;
  editable?: boolean;
  onUpdate?: (index: number, patch: TimelinePatch) => void;
}

type DragKind = 'move' | 'left' | 'right';

interface DragState {
  index: number;
  kind: DragKind;
  startX: number;
  width: number;
  delta: number;
}

function norm(value: number): number {
  const v = Math.round(value) % 1440;
  return v < 0 ? v + 1440 : v;
}

function clamp(value: number, min: number, max: number): number {
  return Math.min(max, Math.max(min, value));
}

function edgeMinutes(
  mode: number, anchor: number, offset: number, time: string,
  sunrise: number, sunset: number
): number {
  if (mode === 1) return (anchor === 1 ? sunset : sunrise) + offset;
  return hhmmToMinutes(time);
}

function timesFrom(
  interval: TimelineInterval,
  sunrise: number,
  sunset: number,
  patch?: TimelinePatch
): { on: number; off: number } {
  const onMode = patch?.onMode ?? interval.onMode;
  const offMode = patch?.offMode ?? interval.offMode;
  const onAnchor = patch?.onAnchor ?? interval.onAnchor;
  const offAnchor = patch?.offAnchor ?? interval.offAnchor;
  const onOffset = patch?.onOffset ?? interval.onOffset;
  const offOffset = patch?.offOffset ?? interval.offOffset;
  const onTime = patch?.on ?? interval.on;
  const offTime = patch?.off ?? interval.off;
  return {
    on: norm(edgeMinutes(onMode, onAnchor, onOffset, onTime, sunrise, sunset)),
    off: norm(edgeMinutes(offMode, offAnchor, offOffset, offTime, sunrise, sunset))
  };
}

function patchFor(
  interval: TimelineInterval,
  sunrise: number,
  sunset: number,
  delta: number,
  kind: DragKind
): TimelinePatch {
  const current = timesFrom(interval, sunrise, sunset);
  const patch: TimelinePatch = {};

  if (kind === 'left' || kind === 'move') {
    if (interval.onMode === 1) {
      patch.onOffset = clamp(interval.onOffset + delta, -720, 720);
    } else {
      patch.on = formatMinutes(norm(current.on + delta));
    }
  }
  if (kind === 'right' || kind === 'move') {
    if (interval.offMode === 1) {
      patch.offOffset = clamp(interval.offOffset + delta, -720, 720);
    } else {
      patch.off = formatMinutes(norm(current.off + delta));
    }
  }

  if (interval.onMode === 0 && interval.offMode === 0) {
    const on = patch.on ? hhmmToMinutes(patch.on) : current.on;
    const off = patch.off ? hhmmToMinutes(patch.off) : current.off;
    if (on === off) {
      if (kind === 'left') patch.on = formatMinutes(norm(off - 5));
      else if (kind === 'right') patch.off = formatMinutes(norm(on + 5));
    }
  }
  return patch;
}

function edgeLabel(mode: number, anchor: number, offset: number, time: string): string {
  if (mode === 1) {
    return `${anchor === 1 ? 'закат' : 'восход'} ${offset >= 0 ? '+' : ''}${offset}`;
  }
  return `время ${time}`;
}

export default function DayTimeline({
  intervals, sunrise, sunset, now, editable = false, onUpdate
}: DayTimelineProps) {
  const trackRef = useRef<HTMLDivElement>(null);
  const [drag, setDrag] = useState<DragState | null>(null);

  useEffect(() => {
    if (!drag) return;

    const onMove = (event: PointerEvent) => {
      const minutes = Math.round(((event.clientX - drag.startX) / drag.width) * 1440 / 5) * 5;
      setDrag(current => current ? { ...current, delta: minutes } : current);
    };

    const onUp = () => {
      const interval = intervals.find(item => item.index === drag.index);
      if (interval && drag.delta !== 0 && onUpdate) {
        onUpdate(interval.index, patchFor(interval, sunrise, sunset, drag.delta, drag.kind));
      }
      setDrag(null);
    };

    window.addEventListener('pointermove', onMove);
    window.addEventListener('pointerup', onUp);
    return () => {
      window.removeEventListener('pointermove', onMove);
      window.removeEventListener('pointerup', onUp);
    };
  }, [drag, intervals, sunrise, sunset, onUpdate]);

  function begin(event: React.PointerEvent, index: number, kind: DragKind) {
    if (!editable) return;
    const track = trackRef.current;
    if (!track) return;
    event.preventDefault();
    event.stopPropagation();
    setDrag({
      index,
      kind,
      startX: event.clientX,
      width: track.getBoundingClientRect().width,
      delta: 0
    });
  }

  const percent = (minutes: number) => `${Math.min(100, Math.max(0, (minutes / 1440) * 100))}%`;
  const sunriseWidth = sunset > sunrise ? ((sunset - sunrise) / 1440) * 100 : 0;

  return (
    <div className="timeline">
      <div className="timeline-track" ref={trackRef}>
        <div
          className="timeline-day"
          style={{ left: percent(sunrise), width: `${sunriseWidth}%` }}
          title={`Световой день: ${formatMinutes(sunrise)}–${formatMinutes(sunset)}`}
        />
        {intervals.flatMap(interval => {
          const dragging = drag && drag.index === interval.index;
          const patch = dragging
            ? patchFor(interval, sunrise, sunset, drag.delta, drag.kind)
            : undefined;
          const times = timesFrom(interval, sunrise, sunset, patch);
          const bothFixed = interval.onMode === 0 && interval.offMode === 0;
          const bothSun = interval.onMode === 1 && interval.offMode === 1;
          const className = `timeline-rule ${bothFixed ? 'fixed' : bothSun ? 'sun' : 'mixed'} ${interval.active ? 'active' : ''}`;
          const blocks = intervalBlocks(formatMinutes(times.on), formatMinutes(times.off));
          const title = `${formatMinutes(times.on)}–${formatMinutes(times.off)} · ` +
            `вкл: ${edgeLabel(interval.onMode, interval.onAnchor, interval.onOffset, interval.on)} · ` +
            `выкл: ${edgeLabel(interval.offMode, interval.offAnchor, interval.offOffset, interval.off)}`;
          return blocks.map((block, part) => (
            <div
              key={`${interval.index}-${part}`}
              className={className}
              style={{ left: percent(block[0]), width: `${((block[1] - block[0]) / 1440) * 100}%` }}
              title={title}
              onPointerDown={event => begin(event, interval.index, 'move')}
            >
              {editable && part === 0 && (
                <span
                  className={`timeline-handle left ${interval.onMode === 1 ? 'sun' : 'fixed'}`}
                  title={`Начало: ${edgeLabel(interval.onMode, interval.onAnchor, interval.onOffset, interval.on)}`}
                  onPointerDown={event => begin(event, interval.index, 'left')}
                />
              )}
              {editable && part === blocks.length - 1 && (
                <span
                  className={`timeline-handle right ${interval.offMode === 1 ? 'sun' : 'fixed'}`}
                  title={`Конец: ${edgeLabel(interval.offMode, interval.offAnchor, interval.offOffset, interval.off)}`}
                  onPointerDown={event => begin(event, interval.index, 'right')}
                />
              )}
              {interval.onMode === 0 && part === 0 && (
                <span className="timeline-rivet left" title="Статичная граница включения" />
              )}
              {interval.offMode === 0 && part === blocks.length - 1 && (
                <span className="timeline-rivet right" title="Статичная граница выключения" />
              )}
            </div>
          ));
        })}
        <div className="timeline-now" style={{ left: percent(now) }} />
      </div>
      <div className="timeline-scale">
        <span>00:00</span>
        <span>06:00</span>
        <span>12:00</span>
        <span>18:00</span>
        <span>24:00</span>
      </div>
      <div className="timeline-legend">
        <span className="timeline-legend-day">световой день {formatMinutes(sunrise)}–{formatMinutes(sunset)}</span>
        <span className="timeline-legend-fixed">по времени</span>
        <span className="timeline-legend-sun">по солнцу</span>
        <span className="timeline-legend-mixed">смешанный</span>
        <span className="timeline-legend-rivet">заклёпка — статичная граница</span>
      </div>
    </div>
  );
}
