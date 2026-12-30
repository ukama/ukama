/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
import "reflect-metadata";

import {
  isNotFound,
  mapUpdateRun,
  mapUpdateWindow,
} from "../../software/datasource/mapper";
import { UPDATE_RUN_STATUS, UPDATE_WEEKDAY } from "../enums";

const NETWORK_ID = "9e82c8b1-a746-4f2c-a80e-f4d14d863ea3";

describe("mapUpdateWindow", () => {
  it("carries the window from the gateway response", () => {
    const res = {
      window: {
        networkId: NETWORK_ID,
        enabled: true,
        days: ["MONDAY", "THURSDAY"],
        startTime: "01:00",
        durationMinutes: 180,
        timezone: "Africa/Kinshasa",
        updatedAt: "2026-12-29T10:00:00Z",
      },
    };
    expect(mapUpdateWindow(res)).toEqual({
      networkId: NETWORK_ID,
      enabled: true,
      days: [UPDATE_WEEKDAY.MONDAY, UPDATE_WEEKDAY.THURSDAY],
      startTime: "01:00",
      durationMinutes: 180,
      timezone: "Africa/Kinshasa",
      updatedAt: "2026-12-29T10:00:00Z",
    });
  });

  it("drops days the schema does not know", () => {
    const res = { window: { days: ["MONDAY", "FUNDAY"] } };
    expect(mapUpdateWindow(res).days).toEqual([UPDATE_WEEKDAY.MONDAY]);
  });

  it("defaults omitted fields to empty values", () => {
    expect(mapUpdateWindow({})).toEqual({
      networkId: "",
      enabled: false,
      days: [],
      startTime: "",
      durationMinutes: 0,
      timezone: "",
      updatedAt: "",
    });
  });
});

describe("mapUpdateRun", () => {
  it("carries the run and its app counts", () => {
    const res = {
      run: {
        id: "run-1",
        networkId: NETWORK_ID,
        status: "updating",
        windowStart: "2026-12-29T01:00:00Z",
        windowEnd: "2026-12-29T04:00:00Z",
        createdAt: "2026-12-29T01:00:05Z",
        updatedAt: "2026-12-29T01:10:00Z",
        apps: [
          {
            name: "gpsd",
            pending: 0,
            sent: 1,
            inProgress: 2,
            done: 3,
            failed: 1,
          },
        ],
      },
    };
    expect(mapUpdateRun(res)).toEqual({
      id: "run-1",
      networkId: NETWORK_ID,
      status: UPDATE_RUN_STATUS.updating,
      windowStart: "2026-12-29T01:00:00Z",
      windowEnd: "2026-12-29T04:00:00Z",
      createdAt: "2026-12-29T01:00:05Z",
      updatedAt: "2026-12-29T01:10:00Z",
      apps: [
        {
          name: "gpsd",
          pending: 0,
          sent: 1,
          inProgress: 2,
          done: 3,
          failed: 1,
        },
      ],
    });
  });

  it("maps a status the schema does not know to unknown", () => {
    const run = mapUpdateRun({ run: { status: "rolled_back" } });
    expect(run.status).toBe(UPDATE_RUN_STATUS.unknown);
  });

  it("defaults a run without apps to an empty list", () => {
    const run = mapUpdateRun({ run: { id: "run-2", status: "not_started" } });
    expect(run.status).toBe(UPDATE_RUN_STATUS.not_started);
    expect(run.apps).toEqual([]);
  });
});

describe("isNotFound", () => {
  it("is true for a 404 from the gateway", () => {
    expect(isNotFound({ extensions: { response: { status: 404 } } })).toBe(
      true
    );
  });

  it("is false for any other failure", () => {
    expect(isNotFound({ extensions: { response: { status: 500 } } })).toBe(
      false
    );
    expect(isNotFound(new Error("socket hang up"))).toBe(false);
    expect(isNotFound(null)).toBe(false);
  });
});
