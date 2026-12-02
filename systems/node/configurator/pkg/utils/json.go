/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package utils

import (
	"fmt"

	"github.com/wI2L/jsondiff"

	log "github.com/sirupsen/logrus"
)

const (
	stateAdded   = 1
	stateDeleted = 2
	stateUpdated = 3
)

func JsonDiff(source []byte, target []byte) ([]string, bool, int, error) {
	change := false
	state := 0

	if source == nil {
		log.Warningf("File may be added in latest commit")
		source = []byte("{}")
		state = stateAdded
	}

	if target == nil {
		log.Warningf("File may be deleted in latest commit")
		return nil, true, stateDeleted, nil
	}

	patch, err := jsondiff.CompareJSON(source, target)
	if err != nil {
		log.Errorf("error comparing json content: %v", err)
		return nil, change, state, fmt.Errorf("error comparing json content: %w", err)
	}

	var changedValues []string
	for _, op := range patch {
		changedValues = append(changedValues, op.String())
		change = true
		state = stateUpdated
	}

	return changedValues, change, state, nil
}
