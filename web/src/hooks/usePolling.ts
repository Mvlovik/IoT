import { useEffect, useRef } from 'react';

/**
 * Последовательный опрос без накопления запросов:
 * следующий запуск планируется только после завершения предыдущего.
 * На скрытой вкладке запросы не отправляются; при возврате — сразу один.
 */
export function usePolling(
  task: () => Promise<unknown> | unknown,
  intervalMs: number,
  enabled = true
): void {
  const taskRef = useRef(task);
  taskRef.current = task;

  useEffect(() => {
    if (!enabled) return;

    let stopped = false;
    let timer: number | undefined;

    const schedule = (ms: number) => {
      if (stopped) return;
      timer = window.setTimeout(tick, ms);
    };

    const tick = async () => {
      if (stopped) return;
      if (document.hidden) {
        schedule(intervalMs);
        return;
      }
      try {
        await taskRef.current();
      } catch {
        // ошибка уже отражена состоянием компонента
      }
      schedule(intervalMs);
    };

    const onVisible = () => {
      if (document.visibilityState !== 'visible' || stopped) return;
      window.clearTimeout(timer);
      void tick();
    };

    void tick();
    document.addEventListener('visibilitychange', onVisible);

    return () => {
      stopped = true;
      window.clearTimeout(timer);
      document.removeEventListener('visibilitychange', onVisible);
    };
  }, [intervalMs, enabled]);
}
