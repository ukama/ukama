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

import AppModal from '@/components/AppModal';
import {
  plural,
  type AppNode,
  type AppUpdate,
  type Readiness,
} from '@/features/software/appUpdates';

export const READINESS_LABEL: Record<Readiness, string> = {
  ready: 'ready',
  updating: 'updating',
  busy: 'busy',
  offline: 'offline',
  starting: 'still starting',
  unavailable: 'not available',
};

const hasSharedSite = (nodes: AppNode[]): boolean => {
  const sites = nodes.flatMap((n) => (n.siteId ? [n.siteId] : []));
  return new Set(sites).size < sites.length;
};

export function UpdateAppDialog({
  update,
  onClose,
  onConfirm,
}: {
  update: AppUpdate;
  onClose: () => void;
  onConfirm: (nodes: AppNode[]) => void;
}) {
  const { app, from, to, nodes } = update;
  const ready = nodes.filter((n) => n.readiness === 'ready');
  const leftOut = nodes.filter((n) => n.readiness !== 'ready');
  return (
    <AppModal
      title={`Update ${app}`}
      width={480}
      onClose={onClose}
      footer={
        <>
          <Button color="inherit" onClick={onClose}>
            Cancel
          </Button>
          <Button
            variant="contained"
            disabled={ready.length === 0}
            onClick={() => onConfirm(ready)}
          >
            Update {plural(ready.length, 'node')}
          </Button>
        </>
      }
    >
      <div className="upd-kv">
        <span className="muted">Version</span>
        <span className="tnum">
          {from} to <b>{to}</b>
        </span>
      </div>
      <div className="upd-kv">
        <span className="muted">Nodes</span>
        <span>
          {ready.length} of {nodes.length} {nodes.length === 1 ? 'is' : 'are'}{' '}
          ready
        </span>
      </div>
      {leftOut.length > 0 && (
        <div className="upd-kv">
          <span className="muted">Left out</span>
          <span>
            {leftOut.map((n) => (
              <div key={n.id}>
                {n.name} is {READINESS_LABEL[n.readiness]}
              </div>
            ))}
          </span>
        </div>
      )}
      <div className="upd-note">
        {app} is down on each node while it updates. If one node fails, it keeps
        the old version and the others carry on.
        {hasSharedSite(ready) &&
          ' Nodes at the same site update one at a time, so keep the console open until they finish.'}
      </div>
    </AppModal>
  );
}

export function AppNodesDialog({
  update,
  onClose,
}: {
  update: AppUpdate;
  onClose: () => void;
}) {
  return (
    <AppModal
      title={`${update.app} on ${plural(update.nodes.length, 'node')}`}
      width={480}
      onClose={onClose}
      footer={
        <Button color="inherit" onClick={onClose}>
          Close
        </Button>
      }
    >
      {update.nodes.map((n) => (
        <div
          key={n.id}
          className="upd-kv"
          style={{ gridTemplateColumns: '1fr auto auto' }}
        >
          <Link className="upd-link" href={`/network/nodes/${n.id}`}>
            {n.name}
          </Link>
          <span className="tnum">{n.current || '—'}</span>
          <span className="muted">{READINESS_LABEL[n.readiness]}</span>
        </div>
      ))}
    </AppModal>
  );
}
