/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"slices"
	"time"

	"github.com/ukama/ukama/systems/node/update-manager/pkg/db"
)

func openPeriod(window *db.Window, now time.Time) (time.Time, time.Time, bool) {
	loc, err := time.LoadLocation(window.Timezone)
	if err != nil {
		return time.Time{}, time.Time{}, false
	}
	from, err := time.Parse(clockLayout, window.StartTime)
	if err != nil {
		return time.Time{}, time.Time{}, false
	}
	to, err := time.Parse(clockLayout, window.EndTime)
	if err != nil {
		return time.Time{}, time.Time{}, false
	}

	local := now.In(loc)
	for _, back := range []int{0, 1} {
		day := local.AddDate(0, 0, -back)
		if !slices.Contains(window.Days, int32(day.Weekday())) {
			continue
		}

		start := time.Date(day.Year(), day.Month(), day.Day(), from.Hour(),
			from.Minute(), 0, 0, loc)
		end := time.Date(day.Year(), day.Month(), day.Day(), to.Hour(),
			to.Minute(), 0, 0, loc)
		if !end.After(start) {
			end = end.AddDate(0, 0, 1)
		}
		if !now.Before(start) && now.Before(end) {
			return start.UTC(), end.UTC(), true
		}
	}

	return time.Time{}, time.Time{}, false
}
