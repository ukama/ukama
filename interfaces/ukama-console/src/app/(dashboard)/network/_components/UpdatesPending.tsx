/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

import Link from 'next/link';
import Button from '@mui/material/Button';
import Chip from '@mui/material/Chip';
import LinearProgress from '@mui/material/LinearProgress';
import Table from '@mui/material/Table';
import TableBody from '@mui/material/TableBody';
import TableCell from '@mui/material/TableCell';
import TableHead from '@mui/material/TableHead';
import TableRow from '@mui/material/TableRow';

import { useElapsed } from '@/features/operations/labels';
import {
  plural,
  type AppNode,
  type AppUpdate,
  type Readiness,
} from '@/features/software/appUpdates';
import { isRunActive, type UpdateRun } from '@/features/software/updateRuns';
import type { SiteOperation } from '@/features/software/useNetworkApps';
import { READINESS_LABEL } from './UpdateAppDialogs';

const NOT_READY: Readiness[] = ['busy', 'starting', 'offline', 'unavailable'];

type FailedNode = AppNode & { failure: string };

/** Failures the software service recorded, plus those of a run started here. */
export function failedNodes(update: AppUpdate, run?: UpdateRun): FailedNode[] {
  const fromRun = new Map(run?.nodes.map((n) => [n.id, n.failure]));
  return update.nodes.flatMap((n) => {
    const failure = n.failure ?? fromRun.get(n.id);
    return failure && n.readiness !== 'updating' ? [{ ...n, failure }] : [];
  });
}

function Progress({
  update,
  run,
  operations,
}: {
  update: AppUpdate;
  run?: UpdateRun;
  operations: ReadonlyMap<string, SiteOperation>;
}) {
  const active = isRunActive(run);
  const updating = update.nodes.filter((n) => n.readiness === 'updating');
  const startedAt = active
    ? run?.startedAt
    : updating
        .flatMap((n) => operations.get(n.id.toLowerCase())?.startedAt ?? [])
        .sort()[0];
  const elapsed = useElapsed(startedAt);
  const total = run?.nodes.length ?? 0;
  const finished =
    run?.nodes.filter((n) => n.state === 'done' || n.state === 'failed')
      .length ?? 0;
  return (
    <div style={{ maxWidth: 260 }}>
      <LinearProgress
        aria-label={`Updating ${update.app}`}
        {...(active
          ? { variant: 'determinate', value: (finished / total) * 100 }
          : {})}
      />
      <div className="upd-line tnum">
        <span className="upd-updating">Updating</span>
        {active
          ? ` · ${finished} of ${plural(total, 'node')} done`
          : ` · ${plural(updating.length, 'node')}`}
        {elapsed && ` · ${elapsed}`}
      </div>
    </div>
  );
}

function AppStatus({
  update,
  failed,
  autoUpdateOn,
  onRetry,
}: {
  update: AppUpdate;
  failed: FailedNode[];
  autoUpdateOn: boolean;
  onRetry: (nodes: AppNode[]) => void;
}) {
  if (autoUpdateOn) {
    return failed.length > 0 ? (
      <Chip variant="err" label="Needs your action" />
    ) : (
      <span className="muted">Waits for the next window</span>
    );
  }
  const count = (r: Readiness) =>
    update.nodes.filter((n) => n.readiness === r).length;
  const ready = count('ready');
  const retryable = failed.filter((n) => n.readiness === 'ready');
  return (
    <>
      <div className="upd-pills">
        <Chip
          variant={ready > 0 ? 'ok' : 'neut'}
          label={`${ready} of ${update.nodes.length} ready`}
        />
        {NOT_READY.filter((r) => count(r) > 0).map((r) => (
          <span key={r} className="muted">
            {count(r)} {READINESS_LABEL[r]}
          </span>
        ))}
      </div>
      {failed.length > 0 && (
        <div className="upd-line">
          <span className="upd-fail">{failed.length} failed:</span>{' '}
          {failed.map((n) => `${n.failure} on ${n.name}`).join(', ')}.{' '}
          {retryable.length > 0 && (
            <button
              type="button"
              className="link"
              onClick={() => onRetry(retryable)}
            >
              Retry
            </button>
          )}
        </div>
      )}
    </>
  );
}

export function PendingTable({
  updates,
  runOf,
  operations,
  autoUpdateOn,
  onUpdate,
  onShowNodes,
}: {
  updates: AppUpdate[];
  runOf: (app: string) => UpdateRun | undefined;
  operations: ReadonlyMap<string, SiteOperation>;
  autoUpdateOn: boolean;
  onUpdate: (update: AppUpdate) => void;
  onShowNodes: (update: AppUpdate) => void;
}) {
  return (
    <div className="card upd-card">
      <div className="upd-head">
        <div className="sec-title">
          {plural(updates.length, 'app')}{' '}
          {updates.length === 1 ? 'has' : 'have'} an update
        </div>
        <div className="upd-sub">
          {autoUpdateOn
            ? 'Auto-update installs these in the next window. You can also update them now.'
            : 'An update goes to every node that is ready. Nodes that are not ready stay pending.'}
        </div>
      </div>
      <div style={{ overflowX: 'auto' }}>
        <Table>
          <TableHead>
            <TableRow>
              <TableCell width="16%">App</TableCell>
              <TableCell width="17%">Version</TableCell>
              <TableCell width="11%">Nodes</TableCell>
              <TableCell>Status</TableCell>
              <TableCell width={180} aria-label="Action" />
            </TableRow>
          </TableHead>
          <TableBody>
            {updates.map((u) => {
              const run = runOf(u.app);
              const inProgress =
                isRunActive(run) ||
                u.nodes.some((n) => n.readiness === 'updating');
              const ready = u.nodes.filter((n) => n.readiness === 'ready');
              return (
                <TableRow key={u.app}>
                  <TableCell className="upd-app">{u.app}</TableCell>
                  <TableCell className="tnum upd-wrap">
                    {u.from} <span className="muted">to</span> <b>{u.to}</b>
                  </TableCell>
                  <TableCell>
                    <button
                      type="button"
                      className="link"
                      onClick={() => onShowNodes(u)}
                    >
                      {plural(u.nodes.length, 'node')}
                    </button>
                  </TableCell>
                  <TableCell className="upd-wrap">
                    {inProgress ? (
                      <Progress update={u} run={run} operations={operations} />
                    ) : (
                      <AppStatus
                        update={u}
                        failed={failedNodes(u, run)}
                        autoUpdateOn={autoUpdateOn}
                        onRetry={(nodes) => onUpdate({ ...u, nodes })}
                      />
                    )}
                  </TableCell>
                  <TableCell align="right">
                    {inProgress ? (
                      <span className="muted">In progress</span>
                    ) : (
                      <Button
                        variant="contained"
                        disabled={ready.length === 0}
                        onClick={() => onUpdate(u)}
                      >
                        {ready.length === 0
                          ? 'Update'
                          : `Update ${plural(ready.length, 'node')}`}
                      </Button>
                    )}
                  </TableCell>
                </TableRow>
              );
            })}
          </TableBody>
        </Table>
      </div>
    </div>
  );
}

export function NeedsActionCard({
  updates,
  runOf,
  onUpdate,
}: {
  updates: AppUpdate[];
  runOf: (app: string) => UpdateRun | undefined;
  onUpdate: (update: AppUpdate) => void;
}) {
  const rows = updates.flatMap((update) =>
    failedNodes(update, runOf(update.app)).map((node) => ({ update, node })),
  );
  if (rows.length === 0) return null;
  const nodeCount = new Set(rows.map((r) => r.node.id)).size;
  return (
    <div className="card upd-card">
      <div className="upd-head">
        <div className="sec-title">
          Needs your action
          <Chip variant="err" label={plural(nodeCount, 'node')} />
        </div>
        <div className="upd-sub">
          Auto-update could not finish on these nodes. Update them by hand.
        </div>
      </div>
      <div style={{ overflowX: 'auto' }}>
        <Table>
          <TableHead>
            <TableRow>
              <TableCell width="18%">Node</TableCell>
              <TableCell>What happened</TableCell>
              <TableCell width={180} aria-label="Action" />
            </TableRow>
          </TableHead>
          <TableBody>
            {rows.map(({ update, node }) => {
              const busy =
                node.readiness !== 'ready' || isRunActive(runOf(update.app));
              return (
                <TableRow key={`${update.app}:${node.id}`}>
                  <TableCell>
                    <Link
                      className="upd-link"
                      href={`/network/nodes/${node.id}`}
                    >
                      {node.name}
                    </Link>
                  </TableCell>
                  <TableCell className="upd-wrap">
                    <b>{update.app}</b> is on {node.current || '—'}. On the last
                    try, {node.failure}.
                  </TableCell>
                  <TableCell align="right">
                    <Button
                      variant="contained"
                      disabled={busy}
                      title={
                        node.readiness === 'ready'
                          ? undefined
                          : `${node.name} is ${READINESS_LABEL[node.readiness]}`
                      }
                      onClick={() => onUpdate({ ...update, nodes: [node] })}
                    >
                      Update node
                    </Button>
                  </TableCell>
                </TableRow>
              );
            })}
          </TableBody>
        </Table>
      </div>
    </div>
  );
}
