/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

import Table from '@mui/material/Table';
import TableBody from '@mui/material/TableBody';
import TableCell from '@mui/material/TableCell';
import TableHead from '@mui/material/TableHead';
import TableRow from '@mui/material/TableRow';

import {
  useLatestUpdateRunQuery,
  useUpdateWindowQuery,
} from '@/client/graphql/software.generated';
import { EmptyState } from '@/components/EmptyState';
import SkeletonTable from '@/components/data-table/SkeletonTable';
import { heldQuery } from '@/lib/heldQuery';
import { POLL_OVERVIEW_MS, visiblePoll } from '@/lib/polling';

import { formatRunTime, runStatusMeta } from './updateWindow';

export default function LastRunPanel({
  networkId,
  pending = false,
}: Readonly<{
  networkId: string;
  pending?: boolean;
}>) {
  const result = useLatestUpdateRunQuery({
    variables: { networkId },
    skip: !networkId,
    fetchPolicy: 'cache-and-network',
    ...visiblePoll(POLL_OVERVIEW_MS),
  });
  const { data, loading } = heldQuery(result, pending);
  const { data: windowData } = useUpdateWindowQuery({
    variables: { networkId },
    skip: !networkId,
  });
  const timezone = windowData?.getUpdateWindow?.timezone;

  if (loading) {
    return <SkeletonTable cols={5} rows={4} />;
  }
  if (!data && result.error) {
    return (
      <EmptyState
        art="error"
        title="Couldn't load the last auto-update"
        sub="The update service didn't respond."
        cta="Try again"
        onCta={() => void result.refetch()}
      />
    );
  }

  const run = data?.getLatestUpdateRun;
  if (!run) {
    return (
      <EmptyState
        art="search"
        title="No auto-update has run yet"
        sub="The result of the last auto-update appears here."
      />
    );
  }

  const meta = runStatusMeta(run.status);
  return (
    <>
      <div style={{ padding: '4px 0 14px' }}>
        <div style={{ fontSize: 14 }}>
          <span style={{ fontWeight: 600, color: meta.color }}>
            {meta.label}
          </span>
          <span className="muted">
            {' · '}
            Window {formatRunTime(run.windowStart, timezone)} to{' '}
            {formatRunTime(run.windowEnd, timezone)}
            {timezone ? ` (${timezone})` : ''}
          </span>
        </div>
        {meta.note && (
          <div style={{ fontSize: 13, color: 'var(--uk-ink-2)', marginTop: 4 }}>
            {meta.note}
          </div>
        )}
      </div>
      {run.apps.length > 0 && (
        <Table>
          <TableHead>
            <TableRow>
              <TableCell>App</TableCell>
              <TableCell align="right">Updated</TableCell>
              <TableCell align="right">Failed</TableCell>
              <TableCell align="right">In progress</TableCell>
              <TableCell align="right">Waiting</TableCell>
            </TableRow>
          </TableHead>
          <TableBody>
            {run.apps.map((app) => (
              <TableRow key={app.name}>
                <TableCell style={{ fontWeight: 600 }}>{app.name}</TableCell>
                <TableCell align="right" className="tnum">
                  {app.done}
                </TableCell>
                <TableCell
                  align="right"
                  className="tnum"
                  style={
                    app.failed > 0
                      ? { fontWeight: 600, color: 'var(--uk-error)' }
                      : undefined
                  }
                >
                  {app.failed}
                </TableCell>
                <TableCell align="right" className="tnum">
                  {app.sent + app.inProgress}
                </TableCell>
                <TableCell align="right" className="tnum">
                  {app.pending}
                </TableCell>
              </TableRow>
            ))}
          </TableBody>
        </Table>
      )}
    </>
  );
}
