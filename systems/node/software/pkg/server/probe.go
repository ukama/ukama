/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"encoding/hex"
	"encoding/json"

	"github.com/ukama/ukama/systems/node/software/pkg/db"
)

// Send the trial's probe ID through Mesh to check bidirectional connectivity.
func (b *backend) probe(node string, data []byte) ([]byte, error) {
	var job db.ManagedUpdate
	var req struct {
		OperationId string `json:"operationId"`
		Nonce       string `json:"nonce"`
		Challenge   string `json:"challenge"`
	}

	if decode(data, &req) != nil || len(req.Nonce) != 32 {
		return nil, errInvalid
	}
	if _, err := hex.DecodeString(req.Nonce); err != nil {
		return nil, errInvalid
	}
	err := b.managed.Where("active_node = ? AND operation_id = ?",
		node, req.OperationId).Take(&job).Error
	if err != nil {
		return nil, err
	}
	live, err := b.validLease(&job)
	if err != nil {
		return nil, err
	}
	if !live {
		return nil, errConflict
	}

	if req.Challenge != "" {
		if req.Challenge != req.Nonce {
			return nil, errConflict
		}
		return data, nil
	}

	body, err := json.Marshal(map[string]string{
		"operationId": job.OperationId, "challenge": req.Nonce,
	})
	if err != nil {
		return nil, err
	}
	err = b.publishMessage(b.orgName+"..."+node, "POST",
		"/starter/v1/update", node, body)
	return nil, err
}
