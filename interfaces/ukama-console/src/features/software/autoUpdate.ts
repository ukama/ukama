/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
export const DAYS = ['Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat', 'Sun'] as const;
export type Day = (typeof DAYS)[number];

const DAY_NAME: Record<Day, string> = {
  Mon: 'Monday',
  Tue: 'Tuesday',
  Wed: 'Wednesday',
  Thu: 'Thursday',
  Fri: 'Friday',
  Sat: 'Saturday',
  Sun: 'Sunday',
};

export const WEEKEND: Day[] = ['Sat', 'Sun'];

export interface AutoUpdateSettings {
  enabled: boolean;
  days: Day[];
  from: string;
  to: string;
  updateOfflineNodes: boolean;
}

export interface AutoUpdateResult {
  app: string;
  from: string;
  to: string;
  result: 'updated' | 'rolled_back' | 'not_started';
  detail: string;
}

export interface AutoUpdateRun {
  startedAt: string;
  endedAt: string;
  results: AutoUpdateResult[];
}

export const DEFAULT_SETTINGS: AutoUpdateSettings = {
  enabled: true,
  days: WEEKEND,
  from: '01:00',
  to: '04:00',
  updateOfflineNodes: true,
};

export function describeDays(days: Day[]): string {
  const names = DAYS.filter((d) => days.includes(d)).map((d) => DAY_NAME[d]);
  if (names.length === DAYS.length) return 'Every day';
  if (names.length < 2) return names.join('');
  return `${names.slice(0, -1).join(', ')} and ${names.at(-1)}`;
}

export function settingsError(s: AutoUpdateSettings): string | undefined {
  if (!s.enabled) return undefined;
  if (s.days.length === 0) return 'Pick at least one day.';
  if (!s.from || !s.to) return 'Set when the window starts and ends.';
  if (s.from === s.to) return 'The window must end at a different time.';
  return undefined;
}

export function nextWindow(
  s: AutoUpdateSettings,
  now: Date = new Date(),
): Date | undefined {
  const [hours = 0, minutes = 0] = s.from.split(':').map(Number);
  for (let ahead = 0; ahead <= 7; ahead++) {
    const start = new Date(now);
    start.setDate(now.getDate() + ahead);
    start.setHours(hours, minutes, 0, 0);
    const day = DAYS[(start.getDay() + 6) % 7]!;
    if (s.days.includes(day) && start > now) return start;
  }
  return undefined;
}

const DAY_AND_DATE: Intl.DateTimeFormatOptions = {
  weekday: 'long',
  day: 'numeric',
  month: 'short',
};

export const formatDay = (d: Date): string =>
  d.toLocaleDateString('en-GB', DAY_AND_DATE).replace(',', '');

export const formatTime = (d: Date): string =>
  d.toLocaleTimeString('en-GB', { hour: '2-digit', minute: '2-digit' });
