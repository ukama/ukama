/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

/** Presentable label + colour for each backend SoftwareStatusType. */
type SoftwareStatus =
  | 'up_to_date'
  | 'update_available'
  | 'update_in_progress'
  | 'update_failed'
  | 'unknown';

const SOFTWARE_STATUS_META: Record<
  SoftwareStatus,
  { label: string; color: string }
> = {
  up_to_date: { label: 'Up to date', color: 'var(--uk-success)' },
  update_available: { label: 'Update available', color: 'var(--uk-ac-dark)' },
  update_in_progress: { label: 'Updating…', color: 'var(--uk-ac-dark)' },
  update_failed: { label: 'Update failed', color: 'var(--uk-error)' },
  unknown: { label: 'Status unknown', color: 'var(--uk-ink-3)' },
};

export const softwareStatusMeta = (status: string) =>
  SOFTWARE_STATUS_META[status as SoftwareStatus] ??
  SOFTWARE_STATUS_META.unknown;
