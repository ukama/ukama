/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

/** Software updates: pending app updates and version history of the network. */
import { useState, type ReactNode } from 'react';
import { useApolloClient } from '@apollo/client';

import { useGetNetworksQuery } from '@/client/graphql/networks.generated';
import AppTabs from '@/components/AppTabs';
import SkeletonTable from '@/components/data-table/SkeletonTable';
import { EmptyState } from '@/components/EmptyState';
import PageHeader from '@/components/PageHeader';
import { useToast } from '@/components/ToastProvider';
import {
  plural,
  type AppNode,
  type AppUpdate,
} from '@/features/software/appUpdates';
import {
  runKey,
  startUpdateRun,
  useUpdateRuns,
} from '@/features/software/updateRuns';
import { useAutoUpdate } from '@/features/software/useAutoUpdate';
import { useNetworkApps } from '@/features/software/useNetworkApps';
import { AutoUpdateCard, AutoUpdateDialog } from './AutoUpdateSettings';
import { AppNodesDialog, UpdateAppDialog } from './UpdateAppDialogs';
import { AppVersionsCard, LastAutoUpdateCard } from './UpdatesHistory';
import { NeedsActionCard, PendingTable } from './UpdatesPending';
import './updates.css';

type Dialog =
  | { kind: 'update'; update: AppUpdate }
  | { kind: 'nodes'; update: AppUpdate }
  | { kind: 'auto' };

export default function UpdatesScreen() {
  const client = useApolloClient();
  const toast = useToast();
  const {
    networkId,
    updates,
    versions,
    operations,
    fetchedAt,
    loading,
    error,
    refetch,
  } = useNetworkApps({ locks: true });
  const { data: networks } = useGetNetworksQuery();
  const networkName =
    networks?.getNetworks.networks.find((n) => n.id === networkId)?.name ??
    'this network';
  const auto = useAutoUpdate(networkId);
  const autoUpdateOn = !!auto?.settings?.enabled;
  const runs = useUpdateRuns((s) => s.runs);
  const runOf = (app: string) => runs[runKey(networkId, app)];

  const [tab, setTab] = useState<'pending' | 'history'>('pending');
  const [dialog, setDialog] = useState<Dialog | null>(null);
  const close = () => setDialog(null);
  const openUpdate = (update: AppUpdate) =>
    setDialog({ kind: 'update', update });

  const start = async (app: string, nodes: AppNode[]) => {
    close();
    const run = await startUpdateRun(client, networkId, app, nodes);
    if (!run) return;
    const done = run.nodes.filter((n) => n.state === 'done').length;
    toast(`${app}: ${done} of ${plural(run.nodes.length, 'node')} updated`);
  };

  const pendingLabel =
    updates.length > 0
      ? `Pending · ${plural(updates.length, 'app')}`
      : 'Pending';

  const inCard = (children: ReactNode) => (
    <div className="card card-pad">{children}</div>
  );

  let content: ReactNode;
  if (loading) {
    content = inCard(<SkeletonTable cols={5} rows={4} />);
  } else if (error) {
    content = inCard(
      <EmptyState
        art="error"
        title="Couldn't load updates"
        sub={error}
        cta="Try again"
        onCta={refetch}
      />,
    );
  } else if (tab === 'history') {
    content = (
      <>
        {auto?.lastRun && <LastAutoUpdateCard run={auto.lastRun} />}
        {versions.length > 0 ? (
          <AppVersionsCard versions={versions} />
        ) : (
          inCard(
            <EmptyState
              title="No apps"
              sub="The nodes of this network have not reported any apps."
            />,
          )
        )}
      </>
    );
  } else if (updates.length === 0) {
    content = inCard(
      <EmptyState
        title="No pending updates"
        sub="Every app on this network runs its latest release."
      />,
    );
  } else {
    content = (
      <PendingTable
        updates={updates}
        runOf={runOf}
        operations={operations}
        autoUpdateOn={autoUpdateOn}
        onUpdate={openUpdate}
        onShowNodes={(update) => setDialog({ kind: 'nodes', update })}
      />
    );
  }

  return (
    <div className="page">
      <PageHeader
        title="Software updates"
        sub={`App updates for the nodes of ${networkName}.`}
        fetchedAt={fetchedAt}
      />
      <div className="upd">
        {tab === 'pending' && auto && (
          <AutoUpdateCard
            settings={auto.settings}
            onEdit={() => setDialog({ kind: 'auto' })}
          />
        )}
        {tab === 'pending' && autoUpdateOn && (
          <NeedsActionCard
            updates={updates}
            runOf={runOf}
            onUpdate={openUpdate}
          />
        )}
        <AppTabs
          tabs={[pendingLabel, 'History']}
          value={tab === 'history' ? 'History' : pendingLabel}
          onChange={(v) => setTab(v === 'History' ? 'history' : 'pending')}
        />
        {content}
      </div>

      {dialog?.kind === 'update' && (
        <UpdateAppDialog
          update={dialog.update}
          onClose={close}
          onConfirm={(nodes) => void start(dialog.update.app, nodes)}
        />
      )}
      {dialog?.kind === 'nodes' && (
        <AppNodesDialog update={dialog.update} onClose={close} />
      )}
      {dialog?.kind === 'auto' && auto && (
        <AutoUpdateDialog
          settings={auto.settings}
          networkName={networkName}
          onClose={close}
          onSave={(settings) => {
            auto.save(settings);
            close();
          }}
        />
      )}
    </div>
  );
}
