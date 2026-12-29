/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

import { UpdateRunStatusEnum, UpdateWeekdayEnum } from '@/client/graphql/types';

// Ordered Sunday first so the index matches Date.getUTCDay().
export const WEEKDAYS: { value: UpdateWeekdayEnum; short: string }[] = [
  { value: UpdateWeekdayEnum.Sunday, short: 'Sun' },
  { value: UpdateWeekdayEnum.Monday, short: 'Mon' },
  { value: UpdateWeekdayEnum.Tuesday, short: 'Tue' },
  { value: UpdateWeekdayEnum.Wednesday, short: 'Wed' },
  { value: UpdateWeekdayEnum.Thursday, short: 'Thu' },
  { value: UpdateWeekdayEnum.Friday, short: 'Fri' },
  { value: UpdateWeekdayEnum.Saturday, short: 'Sat' },
];

export const CLOCK_TIME = /^([01]\d|2[0-3]):[0-5]\d$/;

export const isClockTime = (value: string): boolean => CLOCK_TIME.test(value);

export const isEndAfterStart = (start: string, end: string): boolean =>
  isClockTime(start) && isClockTime(end) && end > start;

export const formatDays = (days: readonly UpdateWeekdayEnum[]): string => {
  if (days.length === 0) return '—';
  if (WEEKDAYS.every((d) => days.includes(d.value))) return 'Every day';
  return WEEKDAYS.filter((d) => days.includes(d.value))
    .map((d) => d.short)
    .join(', ');
};

export const browserTimezone = (): string => {
  try {
    return Intl.DateTimeFormat().resolvedOptions().timeZone || 'UTC';
  } catch {
    return 'UTC';
  }
};

export const timezoneOptions = (current?: string): string[] => {
  const intl = Intl as typeof Intl & {
    supportedValuesOf?: (key: string) => string[];
  };
  const supported = intl.supportedValuesOf?.('timeZone') ?? [];
  const rest = [...(current ? [current] : []), ...supported].filter(
    (tz) => tz !== 'UTC',
  );
  return [
    'UTC',
    ...Array.from(new Set(rest)).sort((a, b) => a.localeCompare(b)),
  ];
};

export interface WindowSchedule {
  days: readonly UpdateWeekdayEnum[];
  startTime: string;
  endTime: string;
  timezone: string;
}

export interface WindowTiming {
  openNow: boolean;
  nextLabel: string;
}

const DAY_LABEL = new Intl.DateTimeFormat('en-US', {
  timeZone: 'UTC',
  weekday: 'short',
  month: 'short',
  day: 'numeric',
});

export const windowTiming = (
  schedule: WindowSchedule,
  now: Date = new Date(),
): WindowTiming | null => {
  const { days, startTime, endTime, timezone } = schedule;
  if (days.length === 0 || !isClockTime(startTime) || !isClockTime(endTime)) {
    return null;
  }

  let parts: Intl.DateTimeFormatPart[];
  try {
    parts = new Intl.DateTimeFormat('en-GB', {
      timeZone: timezone || 'UTC',
      year: 'numeric',
      month: '2-digit',
      day: '2-digit',
      hour: '2-digit',
      minute: '2-digit',
      hourCycle: 'h23',
    }).formatToParts(now);
  } catch {
    return null;
  }
  const part = (type: string) =>
    parts.find((p) => p.type === type)?.value ?? '';
  const year = Number(part('year'));
  const month = Number(part('month'));
  const day = Number(part('day'));
  const time = `${part('hour')}:${part('minute')}`;

  const dateAt = (offset: number) =>
    new Date(Date.UTC(year, month - 1, day + offset));
  const allowed = (date: Date) => {
    const weekday = WEEKDAYS[date.getUTCDay()];
    return weekday ? days.includes(weekday.value) : false;
  };

  const overnight = endTime <= startTime;
  const openNow = overnight
    ? (allowed(dateAt(0)) && time >= startTime) ||
      (allowed(dateAt(-1)) && time < endTime)
    : allowed(dateAt(0)) && time >= startTime && time < endTime;

  for (let offset = 0; offset <= 7; offset += 1) {
    const date = dateAt(offset);
    if (allowed(date) && (offset > 0 || time < startTime)) {
      return {
        openNow,
        nextLabel: `${DAY_LABEL.format(date)}, ${startTime}`,
      };
    }
  }
  return null;
};

export const formatRunTime = (iso: string, timezone?: string): string => {
  const date = new Date(iso);
  if (!iso || Number.isNaN(date.getTime())) return '—';
  const options: Intl.DateTimeFormatOptions = {
    month: 'short',
    day: 'numeric',
    hour: '2-digit',
    minute: '2-digit',
    hourCycle: 'h23',
  };
  try {
    return new Intl.DateTimeFormat('en-US', {
      ...options,
      timeZone: timezone || undefined,
    }).format(date);
  } catch {
    return new Intl.DateTimeFormat('en-US', options).format(date);
  }
};

const RUN_STATUS_META: Record<
  UpdateRunStatusEnum,
  { label: string; color: string; note: string }
> = {
  [UpdateRunStatusEnum.Pending]: {
    label: 'Waiting for nodes',
    color: 'var(--uk-ac-dark)',
    note: 'The run is reserving every online node before it starts.',
  },
  [UpdateRunStatusEnum.Locked]: {
    label: 'Starting',
    color: 'var(--uk-ac-dark)',
    note: 'The nodes are reserved and the first app is about to update.',
  },
  [UpdateRunStatusEnum.Updating]: {
    label: 'Updating…',
    color: 'var(--uk-ac-dark)',
    note: 'Apps update one at a time on every node.',
  },
  [UpdateRunStatusEnum.Done]: {
    label: 'Finished',
    color: 'var(--uk-success)',
    note: 'The run went through every app.',
  },
  [UpdateRunStatusEnum.NotStarted]: {
    label: 'Not started',
    color: 'var(--uk-ink-3)',
    note: 'The window closed before every online node could be reserved. Nothing was updated.',
  },
  [UpdateRunStatusEnum.Unknown]: {
    label: 'Status unknown',
    color: 'var(--uk-ink-3)',
    note: '',
  },
};

export const runStatusMeta = (status: UpdateRunStatusEnum) =>
  RUN_STATUS_META[status] ?? RUN_STATUS_META[UpdateRunStatusEnum.Unknown];
