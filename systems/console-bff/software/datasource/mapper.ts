/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */
import { UPDATE_RUN_STATUS, UPDATE_WEEKDAY } from "../../common/enums";
import {
  PromoteReleaseResponse,
  ReleaseCatalog,
  Softwares,
  StringResponse,
  UpdateRun,
  UpdateWindow,
} from "../resolvers/types";

export const mapSoftwares = (softwares: Softwares): Softwares => {
  return {
    software: softwares.software.map(software => ({
      id: software.id,
      releaseDate: software.releaseDate,
      nodeId: software.nodeId,
      status: software.status,
      changeLog: software.changeLog,
      currentVersion: software.currentVersion,
      desiredVersion: software.desiredVersion,
      name: software.name,
      space: software.space,
      notes: software.notes,
      metricsKeys: software.metricsKeys,
      createdAt: software.createdAt,
      updatedAt: software.updatedAt,
    })),
  };
};

export const mapUpdateSoftware = (
  updateSoftware: StringResponse
): StringResponse => {
  return {
    message: updateSoftware.message,
  };
};

// The api-gateway returns protobuf JSON, so some keys are snake_case
// (json_name overrides); accept both spellings defensively.
interface RawPromoteRelease {
  message?: string;
  name?: string;
  desired_version?: string;
  desiredVersion?: string;
}

interface RawRelease {
  name?: string;
  type?: string;
  version?: string;
  available?: boolean;
  chunked?: boolean;
  desired?: boolean;
  uploaded_at?: string;
  uploadedAt?: string;
}

interface RawReleaseCatalog {
  releases?: RawRelease[];
}

export const mapPromoteRelease = (
  res: RawPromoteRelease
): PromoteReleaseResponse => {
  return {
    message: res?.message ?? "",
    name: res?.name ?? "",
    desiredVersion: res?.desired_version ?? res?.desiredVersion ?? "",
  };
};

export const mapReleaseCatalog = (res: RawReleaseCatalog): ReleaseCatalog => {
  return {
    releases: (res?.releases ?? []).map(r => ({
      name: r?.name ?? "",
      type: r?.type ?? "",
      version: r?.version ?? "",
      available: Boolean(r?.available),
      chunked: Boolean(r?.chunked),
      desired: Boolean(r?.desired),
      uploadedAt: r?.uploaded_at ?? r?.uploadedAt ?? "",
    })),
  };
};

interface RawUpdateWindow {
  networkId?: string;
  enabled?: boolean;
  days?: string[];
  startTime?: string;
  durationMinutes?: number;
  timezone?: string;
  updatedAt?: string;
}

interface RawUpdateRunApp {
  name?: string;
  pending?: number;
  sent?: number;
  inProgress?: number;
  done?: number;
  failed?: number;
}

interface RawUpdateRun {
  id?: string;
  networkId?: string;
  status?: string;
  windowStart?: string;
  windowEnd?: string;
  createdAt?: string;
  updatedAt?: string;
  apps?: RawUpdateRunApp[];
}

const WEEKDAYS = new Set<string>(Object.values(UPDATE_WEEKDAY));
const RUN_STATUSES = new Set<string>(Object.values(UPDATE_RUN_STATUS));

export const isNotFound = (error: unknown): boolean => {
  const err = error as { extensions?: { response?: { status?: number } } };
  return err?.extensions?.response?.status === 404;
};

export const mapUpdateWindow = (res: {
  window?: RawUpdateWindow;
}): UpdateWindow => {
  const w = res?.window ?? {};
  return {
    networkId: w.networkId ?? "",
    enabled: Boolean(w.enabled),
    days: (w.days ?? []).filter((d): d is UPDATE_WEEKDAY => WEEKDAYS.has(d)),
    startTime: w.startTime ?? "",
    durationMinutes: w.durationMinutes ?? 0,
    timezone: w.timezone ?? "",
    updatedAt: w.updatedAt ?? "",
  };
};

export const mapUpdateRun = (res: { run?: RawUpdateRun }): UpdateRun => {
  const r = res?.run ?? {};
  const status = r.status ?? "";
  return {
    id: r.id ?? "",
    networkId: r.networkId ?? "",
    status: RUN_STATUSES.has(status)
      ? (status as UPDATE_RUN_STATUS)
      : UPDATE_RUN_STATUS.unknown,
    windowStart: r.windowStart ?? "",
    windowEnd: r.windowEnd ?? "",
    createdAt: r.createdAt ?? "",
    updatedAt: r.updatedAt ?? "",
    apps: (r.apps ?? []).map(a => ({
      name: a?.name ?? "",
      pending: a?.pending ?? 0,
      sent: a?.sent ?? 0,
      inProgress: a?.inProgress ?? 0,
      done: a?.done ?? 0,
      failed: a?.failed ?? 0,
    })),
  };
};
