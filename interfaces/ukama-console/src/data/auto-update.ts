/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
import type { AutoUpdateRun } from '@/features/software/autoUpdate';

/** Sample run from the design, shown only in the auto-update preview. */
export const SAMPLE_AUTO_UPDATE_RUN: AutoUpdateRun = {
  startedAt: '2026-12-20T01:00:00',
  endedAt: '2026-12-20T02:35:00',
  results: [
    {
      app: 'configd',
      from: '2.0.1',
      to: '2.1.0',
      result: 'updated',
      detail: '5 of 6 nodes. tower-ridge-01 was offline.',
    },
    {
      app: 'meshd',
      from: '1.2.2',
      to: '1.2.3',
      result: 'rolled_back',
      detail:
        'It failed on one node, so the nodes went back to 1.2.2. It is tried again in the next window.',
    },
    {
      app: 'wimcd',
      from: '0.9.4',
      to: '0.9.5',
      result: 'not_started',
      detail: 'Too little window time was left. It waits for the next window.',
    },
  ],
};
