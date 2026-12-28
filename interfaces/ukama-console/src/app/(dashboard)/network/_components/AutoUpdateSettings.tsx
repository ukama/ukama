/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

import { useState } from 'react';
import Button from '@mui/material/Button';
import Checkbox from '@mui/material/Checkbox';
import Switch from '@mui/material/Switch';
import TextField from '@mui/material/TextField';

import AppModal from '@/components/AppModal';
import {
  DAYS,
  DEFAULT_SETTINGS,
  WEEKEND,
  describeDays,
  formatDay,
  formatTime,
  nextWindow,
  settingsError,
  type AutoUpdateSettings,
  type Day,
} from '@/features/software/autoUpdate';

export function AutoUpdateCard({
  settings,
  onEdit,
}: {
  settings?: AutoUpdateSettings;
  onEdit: () => void;
}) {
  const on = !!settings?.enabled;
  const next = on ? nextWindow(settings) : undefined;
  return (
    <div className="card upd-row" style={{ padding: '14px 20px' }}>
      <div>
        <div className="upd-strong">Auto-update is {on ? 'on' : 'off'}</div>
        <div className="upd-sub">
          {on ? (
            <>
              {describeDays(settings.days)}, {settings.from} to {settings.to}.
              {settings.updateOfflineNodes &&
                ' Offline nodes update when they come back.'}
              {next && ` Next window: ${formatDay(next)}, ${formatTime(next)}.`}
            </>
          ) : (
            'Turn it on to install new releases by themselves on the days and hours you choose.'
          )}
        </div>
      </div>
      <Button variant="outlined" sx={{ flex: 'none' }} onClick={onEdit}>
        {on ? 'Edit' : 'Set up auto-update'}
      </Button>
    </div>
  );
}

export function AutoUpdateDialog({
  settings,
  networkName,
  onClose,
  onSave,
}: {
  settings?: AutoUpdateSettings;
  networkName: string;
  onClose: () => void;
  onSave: (settings: AutoUpdateSettings) => void;
}) {
  const [draft, setDraft] = useState(settings ?? DEFAULT_SETTINGS);
  const patch = (p: Partial<AutoUpdateSettings>) =>
    setDraft((d) => ({ ...d, ...p }));
  const toggleDay = (day: Day) =>
    patch({
      days: DAYS.filter((d) => draft.days.includes(d) !== (d === day)),
    });
  const error = settingsError(draft);
  const off = !draft.enabled;
  const days = describeDays(draft.days);

  let summary = `New releases install on ${days}, between ${draft.from} and ${draft.to}.`;
  if (off) summary = 'New releases wait until someone updates them by hand.';
  else if (days === 'Every day')
    summary = `New releases install every day, between ${draft.from} and ${draft.to}.`;

  return (
    <AppModal
      title={settings ? 'Edit auto-update' : 'Set up auto-update'}
      width={560}
      onClose={onClose}
      footer={
        <>
          <Button color="inherit" onClick={onClose}>
            Cancel
          </Button>
          <Button
            variant="contained"
            disabled={!!error}
            onClick={() => onSave(draft)}
          >
            Save
          </Button>
        </>
      }
    >
      <label className="upd-box" style={{ justifyContent: 'space-between' }}>
        <span>
          <span className="upd-strong">Install new releases automatically</span>
          <div className="upd-sub">
            For every app on the nodes of {networkName}.
          </div>
        </span>
        <Switch
          checked={draft.enabled}
          onChange={(_, enabled) => patch({ enabled })}
        />
      </label>

      <div className="upd-field" role="group" aria-labelledby="auto-days">
        <div className="upd-row">
          <span id="auto-days" className="flabel" style={{ margin: 0 }}>
            Days
          </span>
          <span style={{ display: 'flex', gap: 14 }}>
            <button
              type="button"
              className="link"
              disabled={off}
              onClick={() => patch({ days: [...DAYS] })}
            >
              Every day
            </button>
            <button
              type="button"
              className="link"
              disabled={off}
              onClick={() => patch({ days: WEEKEND })}
            >
              Weekends
            </button>
          </span>
        </div>
        <div className="upd-days">
          {DAYS.map((d) => (
            <button
              key={d}
              type="button"
              className="upd-day"
              aria-pressed={draft.days.includes(d)}
              disabled={off}
              onClick={() => toggleDay(d)}
            >
              {d}
            </button>
          ))}
        </div>
      </div>

      <div className="upd-field">
        <span className="flabel">Update window</span>
        <div style={{ display: 'flex', alignItems: 'center', gap: 10 }}>
          <span>From</span>
          <TextField
            type="time"
            size="small"
            value={draft.from}
            disabled={off}
            onChange={(e) => patch({ from: e.target.value })}
            slotProps={{ htmlInput: { 'aria-label': 'Window start' } }}
          />
          <span>to</span>
          <TextField
            type="time"
            size="small"
            value={draft.to}
            disabled={off}
            onChange={(e) => patch({ to: e.target.value })}
            slotProps={{ htmlInput: { 'aria-label': 'Window end' } }}
          />
        </div>
        <div className="ff-hint">
          Pick hours when traffic is low. Times are in the network&apos;s time
          zone.
        </div>
      </div>

      <label className="upd-box upd-field">
        <Checkbox
          sx={{ p: 0 }}
          checked={draft.updateOfflineNodes}
          disabled={off}
          onChange={(_, updateOfflineNodes) => patch({ updateOfflineNodes })}
        />
        <span>
          <span className="upd-strong">
            Update offline nodes when they come back
          </span>
          <div className="upd-sub">
            A node that missed the window updates as soon as it is back online.
          </div>
        </span>
      </label>

      {error ? (
        <div className="ff-err" role="alert">
          {error}
        </div>
      ) : (
        <div className="upd-note info">{summary}</div>
      )}
    </AppModal>
  );
}
