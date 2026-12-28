/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

import Chip from '@mui/material/Chip';
import Table from '@mui/material/Table';
import TableBody from '@mui/material/TableBody';
import TableCell from '@mui/material/TableCell';
import TableHead from '@mui/material/TableHead';
import TableRow from '@mui/material/TableRow';

import { plural, type AppVersion } from '@/features/software/appUpdates';
import {
  formatDay,
  formatTime,
  type AutoUpdateResult,
  type AutoUpdateRun,
} from '@/features/software/autoUpdate';

const RESULT: Record<
  AutoUpdateResult['result'],
  { variant: 'ok' | 'err' | 'neut'; label: string }
> = {
  updated: { variant: 'ok', label: 'Updated' },
  rolled_back: { variant: 'err', label: 'Rolled back' },
  not_started: { variant: 'neut', label: 'Not started' },
};

export function LastAutoUpdateCard({ run }: { run: AutoUpdateRun }) {
  const start = new Date(run.startedAt);
  const end = new Date(run.endedAt);
  return (
    <div className="card upd-card">
      <div className="upd-head upd-row">
        <div className="sec-title">Last auto-update</div>
        <span className="muted tnum" style={{ fontSize: 13 }}>
          {formatDay(start)}, {formatTime(start)} to {formatTime(end)}
        </span>
      </div>
      <div style={{ overflowX: 'auto' }}>
        <Table>
          <TableHead>
            <TableRow>
              <TableCell width="16%">App</TableCell>
              <TableCell width="17%">Version</TableCell>
              <TableCell width="15%">Result</TableCell>
              <TableCell>Detail</TableCell>
            </TableRow>
          </TableHead>
          <TableBody>
            {run.results.map((r) => (
              <TableRow key={r.app}>
                <TableCell className="upd-app">{r.app}</TableCell>
                <TableCell className="tnum">
                  {r.from} <span className="muted">to</span> <b>{r.to}</b>
                </TableCell>
                <TableCell>
                  <Chip {...RESULT[r.result]} />
                </TableCell>
                <TableCell className="upd-wrap">{r.detail}</TableCell>
              </TableRow>
            ))}
          </TableBody>
        </Table>
      </div>
    </div>
  );
}

export function AppVersionsCard({ versions }: { versions: AppVersion[] }) {
  return (
    <div className="card upd-card">
      <div className="upd-head">
        <div className="sec-title">{plural(versions.length, 'app')}</div>
        <div className="upd-sub">
          The version each app runs now and the one it ran before.
        </div>
      </div>
      <div style={{ overflowX: 'auto' }}>
        <Table>
          <TableHead>
            <TableRow>
              <TableCell>App</TableCell>
              <TableCell>Current version</TableCell>
              <TableCell>Previous version</TableCell>
            </TableRow>
          </TableHead>
          <TableBody>
            {versions.map((v) => (
              <TableRow key={v.app}>
                <TableCell className="upd-app">{v.app}</TableCell>
                <TableCell className="tnum upd-wrap">{v.current}</TableCell>
                <TableCell className="tnum upd-wrap muted">
                  {v.previous}
                </TableCell>
              </TableRow>
            ))}
          </TableBody>
        </Table>
      </div>
    </div>
  );
}
