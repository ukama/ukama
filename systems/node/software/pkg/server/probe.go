/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"encoding/json"
	"regexp"

	"github.com/ukama/ukama/systems/node/software/pkg/db"
)

var noncePattern = regexp.MustCompile(`^[a-f0-9]{32}$`)

// Send the trial nonce back on the command route. A health response
// alone cannot show that a new command can reach Starter.
func (s *SoftwareServer) probe(node, id, nonce string) error {
	var job db.ManagedUpdate

	if id == "" || !noncePattern.MatchString(nonce) {
		return errInvalid
	}
	err := s.managed.Where("active_node = ? AND operation_id = ?",
		node, id).Take(&job).Error
	if err != nil {
		return err
	}
	live, err := s.validLease(&job)
	if err != nil {
		return err
	}
	if !live {
		return errConflict
	}
	// Starter has begun its trial. A delayed delivery failure for an
	// earlier attempt must not override the trial's final outcome.
	if !job.Delivered {
		if err = s.markDelivered(node, id, job.Fence); err != nil {
			return err
		}
	}
	data, err := json.Marshal(map[string]string{
		"operationId": id, "challenge": nonce,
	})
	if err != nil {
		return err
	}
	// Keep probe delivery separate from the install receipt.
	return s.publishMessage(s.orgName+"..."+node, "POST", starterUpdatePath,
		node, data, &db.ManagedUpdate{ExpiresAt: job.ExpiresAt})
}
