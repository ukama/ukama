/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"testing"
	"time"

	"github.com/stretchr/testify/assert"

	"github.com/ukama/ukama/systems/node/update-manager/pkg/db"
)

func utc(day, hour, minute int) time.Time {
	return time.Date(2026, time.December, day, hour, minute, 0, 0, time.UTC)
}

func TestOpenPeriod(t *testing.T) {
	night := &db.Window{Days: []int32{1}, StartTime: "01:00", DurationMinutes: 180,
		Timezone: "UTC"}
	overMidnight := &db.Window{Days: []int32{1}, StartTime: "23:00", DurationMinutes: 180,
		Timezone: "UTC"}
	karachi := &db.Window{Days: []int32{1}, StartTime: "01:00", DurationMinutes: 180,
		Timezone: "Asia/Karachi"}

	tests := []struct {
		name   string
		window *db.Window
		now    time.Time
		open   bool
		start  time.Time
		end    time.Time
	}{
		{"inside", night, utc(28, 2, 30), true, utc(28, 1, 0), utc(28, 4, 0)},
		{"at the start", night, utc(28, 1, 0), true, utc(28, 1, 0), utc(28, 4, 0)},
		{"at the end", night, utc(28, 4, 0), false, time.Time{}, time.Time{}},
		{"before the start", night, utc(28, 0, 59), false, time.Time{}, time.Time{}},
		{"another day", night, utc(29, 2, 30), false, time.Time{}, time.Time{}},
		{"over midnight, first day", overMidnight, utc(28, 23, 30), true,
			utc(28, 23, 0), utc(29, 2, 0)},
		{"over midnight, next day", overMidnight, utc(29, 1, 30), true,
			utc(28, 23, 0), utc(29, 2, 0)},
		{"over midnight, closed", overMidnight, utc(29, 2, 0), false,
			time.Time{}, time.Time{}},
		{"over midnight, day before", overMidnight, utc(28, 1, 30), false,
			time.Time{}, time.Time{}},
		{"timezone, open", karachi, utc(27, 21, 0), true, utc(27, 20, 0), utc(27, 23, 0)},
		{"timezone, closed", karachi, utc(28, 2, 30), false, time.Time{}, time.Time{}},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			start, end, open := openPeriod(tt.window, tt.now)

			assert.Equal(t, tt.open, open)
			assert.True(t, tt.start.Equal(start), "start %s", start)
			assert.True(t, tt.end.Equal(end), "end %s", end)
		})
	}
}

func TestOpenPeriod_InvalidWindow(t *testing.T) {
	tests := []*db.Window{
		{Days: []int32{1}, StartTime: "01:00", DurationMinutes: 180, Timezone: "Mars/Olympus"},
		{Days: []int32{1}, StartTime: "soon", DurationMinutes: 180, Timezone: "UTC"},
		{Days: []int32{1}, StartTime: "01:00", Timezone: "UTC"},
	}

	for _, window := range tests {
		_, _, open := openPeriod(window, utc(28, 2, 30))
		assert.False(t, open)
	}
}
