/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
import { SoftwareStatusEnum } from '@/client/graphql/types';

export interface SoftwareRow {
  nodeId: string;
  name: string;
  status: SoftwareStatusEnum;
  currentVersion: string;
  desiredVersion: string;
  changeLog: string[];
}

export interface NetworkNode {
  id: string;
  name: string;
  siteId?: string;
  connectivity: string;
  state: string;
}

export type Readiness =
  'ready' | 'updating' | 'busy' | 'offline' | 'starting' | 'unavailable';

export interface AppNode {
  id: string;
  name: string;
  siteId?: string;
  current: string;
  target: string;
  readiness: Readiness;
  failure?: string;
}

export interface AppUpdate {
  app: string;
  from: string;
  to: string;
  nodes: AppNode[];
}

export interface AppVersion {
  app: string;
  current: string;
  previous: string;
}

const STARTING_STATES = new Set(['unknown', 'initializing', 'configuring']);
const UPDATABLE_STATES = new Set(['ready', 'operational', 'faulty']);

const PENDING = new Set<SoftwareStatusEnum>([
  SoftwareStatusEnum.UpdateAvailable,
  SoftwareStatusEnum.UpdateFailed,
  SoftwareStatusEnum.UpdateInProgress,
]);

export const plural = (n: number, noun: string): string =>
  `${n} ${noun}${n === 1 ? '' : 's'}`;

export function readinessOf(
  node: NetworkNode,
  status: SoftwareStatusEnum,
  siteBusy: boolean,
): Readiness {
  if (status === SoftwareStatusEnum.UpdateInProgress) return 'updating';
  if (node.connectivity.toLowerCase() !== 'online') return 'offline';
  const state = node.state.toLowerCase();
  if (siteBusy || state === 'updating') return 'busy';
  if (UPDATABLE_STATES.has(state)) return 'ready';
  return STARTING_STATES.has(state) ? 'starting' : 'unavailable';
}

// The software service logs a node result as "<operation> <version> <phase> [reason]".
const RESULT =
  /^\S+ (\S+) (completed|rolledBack|rollbackFailed|failed|rejected|unconfirmed)(?: (.+))?$/;

const PHASE_TEXT: Record<string, string> = {
  rolledBack: 'the app went back to the old version',
  rollbackFailed: 'the roll back failed',
  failed: 'the update failed',
  rejected: 'the update was rejected',
  unconfirmed: 'the update was not confirmed',
};

export function failureText(changeLog: string[]): string {
  const last = changeLog.at(-1) ?? '';
  if (last.startsWith('Update timed out')) return 'the update timed out';
  const [, , phase = '', reason] = RESULT.exec(last) ?? [];
  const text = PHASE_TEXT[phase] ?? 'the update failed';
  return reason ? `${text} (${reason})` : text;
}

function installedVersions(changeLog: string[]): string[] {
  return changeLog.flatMap((entry) => {
    const legacy = /^Software successfully updated to version (\S+)$/.exec(
      entry,
    );
    if (legacy?.[1]) return [legacy[1]];
    const [, version, phase] = RESULT.exec(entry) ?? [];
    return version && phase === 'completed' ? [version] : [];
  });
}

export const sameVersion = (a: string, b: string): boolean =>
  a.replace(/^v(?=\d)/, '') === b.replace(/^v(?=\d)/, '');

const join = (values: string[]): string =>
  [...new Set(values.filter(Boolean))].sort().join(', ');

const byName = <T extends { name: string }>(a: T, b: T): number =>
  a.name.localeCompare(b.name);

const nodesByKey = (nodes: NetworkNode[]): Map<string, NetworkNode> =>
  new Map(nodes.map((n) => [n.id.toLowerCase(), n]));

function groupByApp(rows: SoftwareRow[]): [string, SoftwareRow[]][] {
  const groups = new Map<string, SoftwareRow[]>();
  for (const row of rows) {
    const group = groups.get(row.name);
    if (group) group.push(row);
    else groups.set(row.name, [row]);
  }
  return [...groups].sort(([a], [b]) => a.localeCompare(b));
}

export function buildAppUpdates(
  software: SoftwareRow[],
  nodes: NetworkNode[],
  busySites: ReadonlySet<string>,
): AppUpdate[] {
  const byKey = nodesByKey(nodes);
  const rows = software.filter(
    (s) => PENDING.has(s.status) && byKey.has(s.nodeId.toLowerCase()),
  );
  return groupByApp(rows).map(([app, group]) => ({
    app,
    from: join(group.map((s) => s.currentVersion)) || '—',
    to: join(group.map((s) => s.desiredVersion)) || '—',
    nodes: group
      .map((s) => {
        const node = byKey.get(s.nodeId.toLowerCase())!;
        return {
          id: node.id,
          name: node.name,
          siteId: node.siteId,
          current: s.currentVersion,
          target: s.desiredVersion,
          readiness: readinessOf(
            node,
            s.status,
            !!node.siteId && busySites.has(node.siteId),
          ),
          failure:
            s.status === SoftwareStatusEnum.UpdateFailed
              ? failureText(s.changeLog)
              : undefined,
        };
      })
      .sort(byName),
  }));
}

export function buildAppVersions(
  software: SoftwareRow[],
  nodes: NetworkNode[],
): AppVersion[] {
  const byKey = nodesByKey(nodes);
  const rows = software.filter((s) => byKey.has(s.nodeId.toLowerCase()));
  return groupByApp(rows).map(([app, group]) => {
    const installed = group.map((s) => installedVersions(s.changeLog));
    const previous = join(
      group.map(
        (s, i) =>
          installed[i]!.findLast((v) => !sameVersion(v, s.currentVersion)) ??
          '',
      ),
    );
    const updated = installed.some((versions) => versions.length > 0);
    return {
      app,
      current: join(group.map((s) => s.currentVersion)) || '—',
      previous: previous || (updated ? 'Not recorded' : 'None'),
    };
  });
}
