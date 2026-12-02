/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package utils

import (
	"testing"

	"github.com/stretchr/testify/assert"
)

func TestJsonDiff(t *testing.T) {
	tests := []struct {
		name      string
		source    []byte
		target    []byte
		wantDiff  bool
		wantState int
		wantErr   bool
	}{
		{name: "Updated", source: []byte(`{"mnc":"01"}`), target: []byte(`{"mnc":"02"}`),
			wantDiff: true, wantState: stateUpdated},
		{name: "FormattingOnly", source: []byte(`{"mnc":"01"}`),
			target: []byte(`{ "mnc": "01" }`)},
		{name: "AddedWithContent", target: []byte(`{"mnc":"01"}`), wantDiff: true,
			wantState: stateUpdated},
		{name: "AddedEmpty", target: []byte(`{}`), wantState: stateAdded},
		{name: "Deleted", source: []byte(`{"mnc":"01"}`), wantDiff: true,
			wantState: stateDeleted},
		{name: "InvalidJson", source: []byte(`{"mnc":"01"}`), target: []byte(`{"mnc":`),
			wantErr: true},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			changes, diff, state, err := JsonDiff(tt.source, tt.target)

			if tt.wantErr {
				assert.Error(t, err)
				return
			}
			assert.NoError(t, err)
			assert.Equal(t, tt.wantDiff, diff)
			assert.Equal(t, tt.wantState, state)
			assert.Equal(t, tt.wantDiff && tt.wantState == stateUpdated, len(changes) > 0)
		})
	}
}
