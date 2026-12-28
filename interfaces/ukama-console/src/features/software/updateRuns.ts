/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
import type { ApolloClient } from '@apollo/client';
import { create } from 'zustand';

import {
  GetSiteOperationStatusDocument,
  type GetSiteOperationStatusQuery,
} from '@/client/graphql/operation.generated';
import {
  SoftwareDocument,
  UpdateSoftwareDocument,
  type SoftwareQuery,
} from '@/client/graphql/software.generated';
import { SoftwareStatusEnum } from '@/client/graphql/types';
import { failureText, sameVersion, type AppNode } from './appUpdates';

const POLL_MS = 5_000;
const LOCK_WAIT_MS = 10 * 60_000;
const RESULT_WAIT_MS = 30 * 60_000;

type Client = ApolloClient<object>;

export interface RunNode {
  id: string;
  name: string;
  state: 'queued' | 'updating' | 'done' | 'failed';
  failure?: string;
}

export interface UpdateRun {
  networkId: string;
  app: string;
  startedAt: string;
  nodes: RunNode[];
}

interface UpdateRunsState {
  runs: Record<string, UpdateRun>;
  setRun: (key: string, run: UpdateRun) => void;
  setNode: (key: string, id: string, patch: Partial<RunNode>) => void;
}

export const runKey = (networkId: string, app: string): string =>
  `${networkId}:${app}`;

export const isRunActive = (run?: UpdateRun): boolean =>
  !!run?.nodes.some((n) => n.state === 'queued' || n.state === 'updating');

export const useUpdateRuns = create<UpdateRunsState>()((set) => ({
  runs: {},
  setRun: (key, run) => set((s) => ({ runs: { ...s.runs, [key]: run } })),
  setNode: (key, id, patch) =>
    set((s) => {
      const run = s.runs[key];
      if (!run) return s;
      const nodes = run.nodes.map((n) =>
        n.id === id ? { ...n, ...patch } : n,
      );
      return { runs: { ...s.runs, [key]: { ...run, nodes } } };
    }),
}));

const sleep = (ms: number) => new Promise((r) => setTimeout(r, ms));

async function poll<T>(
  waitMs: number,
  read: () => Promise<T | undefined>,
): Promise<T | undefined> {
  const deadline = Date.now() + waitMs;
  while (Date.now() < deadline) {
    const value = await read().catch(() => undefined);
    if (value !== undefined) return value;
    await sleep(POLL_MS);
  }
  return undefined;
}

const siteIsFree = (client: Client, siteId: string) =>
  poll(LOCK_WAIT_MS, async () => {
    const { data } = await client.query<GetSiteOperationStatusQuery>({
      query: GetSiteOperationStatusDocument,
      variables: { siteId },
      fetchPolicy: 'network-only',
    });
    return data.getSiteOperationStatus.busy ? undefined : true;
  });

const updateResult = (client: Client, app: string, node: AppNode) =>
  poll(RESULT_WAIT_MS, async () => {
    const { data } = await client.query<SoftwareQuery>({
      query: SoftwareDocument,
      variables: {
        data: {
          name: app,
          nodeId: node.id,
          status: SoftwareStatusEnum.Unknown,
        },
      },
      fetchPolicy: 'network-only',
    });
    const row = data.getSoftwares.software.find((s) => s.name === app);
    if (!row || row.status === SoftwareStatusEnum.UpdateInProgress) {
      return undefined;
    }
    const updated =
      row.status === SoftwareStatusEnum.UpToDate ||
      sameVersion(row.currentVersion, node.target);
    return { failure: updated ? undefined : failureText(row.changeLog) };
  });

async function updateNode(
  client: Client,
  app: string,
  node: AppNode,
  onSent: () => void,
): Promise<string | undefined> {
  if (node.siteId && !(await siteIsFree(client, node.siteId))) {
    return 'the wait for a free site timed out';
  }
  try {
    await client.mutate({
      mutation: UpdateSoftwareDocument,
      variables: { data: { name: app, nodeId: node.id, tag: node.target } },
    });
  } catch {
    return 'the update could not start';
  }
  onSent();
  const result = await updateResult(client, app, node);
  return result ? result.failure : 'no result arrived';
}

// The software service refuses an update while another node of the site is locked.
const siteQueues = new Map<string, Promise<void>>();

function enqueue(queue: string, task: () => Promise<void>): Promise<void> {
  const next = (siteQueues.get(queue) ?? Promise.resolve()).then(task);
  siteQueues.set(queue, next);
  return next;
}

export async function startUpdateRun(
  client: Client,
  networkId: string,
  app: string,
  nodes: AppNode[],
): Promise<UpdateRun | undefined> {
  const key = runKey(networkId, app);
  const { runs, setRun, setNode } = useUpdateRuns.getState();
  if (nodes.length === 0 || isRunActive(runs[key])) return undefined;

  setRun(key, {
    networkId,
    app,
    startedAt: new Date().toISOString(),
    nodes: nodes.map(({ id, name }) => ({ id, name, state: 'queued' })),
  });

  const refresh = () =>
    client.refetchQueries({ include: ['Software'] }).catch(() => undefined);

  await Promise.all(
    nodes.map((node) =>
      enqueue(node.siteId ?? node.id, async () => {
        setNode(key, node.id, { state: 'updating' });
        const failure = await updateNode(client, app, node, () => {
          void refresh();
        });
        setNode(key, node.id, { state: failure ? 'failed' : 'done', failure });
        await refresh();
      }),
    ),
  );
  return useUpdateRuns.getState().runs[key];
}
