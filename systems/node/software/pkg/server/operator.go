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
	"net/url"
	"strconv"

	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"gorm.io/gorm/clause"
)

func (s *SoftwareServer) releaseDigest(node, name, tag string) (string, error) {
	var pin db.ReleaseDigest

	err := s.managed.Where("node_id = ? AND name = ? AND tag = ?",
		node, name, tag).Take(&pin).Error
	return pin.SHA256, err
}

// Only an operator can pin a digest. A retry cannot change the same tag.
func (b *backend) pin(data []byte) error {
	var pin db.ReleaseDigest

	if decode(data, &pin) != nil || boardOf(pin.NodeId) == "" ||
		!token.MatchString(pin.Name) || !exactTag(pin.Tag) ||
		!digest.MatchString(pin.SHA256) {
		return errInvalid
	}
	skip := clause.OnConflict{DoNothing: true}
	if err := b.managed.Clauses(skip).Create(&pin).Error; err != nil {
		return err
	}
	sha, err := b.releaseDigest(pin.NodeId, pin.Name, pin.Tag)
	if err != nil {
		return err
	}
	if sha != pin.SHA256 {
		return errConflict
	}
	return nil
}

func (b *backend) status(node, board string, id int64) ([]byte, error) {
	var job db.Repair
	var request repairRequest

	if board == "" || boardOf(node) != board || id < 1 {
		return nil, errInvalid
	}
	err := b.managed.Where("node_id = ? AND board = ?", node, board).
		Where("repair_id = ?", id).Take(&job).Error
	if err != nil {
		return nil, err
	}
	if err := decode(job.Request, &request); err != nil {
		return nil, err
	}
	request.URL = ""
	return json.Marshal(map[string]any{
		"request": request, "phase": job.Phase, "reason": job.Reason,
		"active": job.ActiveNode != nil, "updatedAt": job.UpdatedAt,
	})
}

func (b *backend) operator(route string, data []byte,
	q url.Values) ([]byte, error) {

	var req repairRequest

	switch route {
	case "POST /v1/updates/digest":
		return data, b.pin(data)
	case "POST /v1/repairs":
		if decode(data, &req) != nil {
			return nil, errInvalid
		}
		if err := b.queue(req); err != nil {
			return nil, err
		}
		return b.status(req.NodeId, req.Board, req.RepairId)
	case "GET /v1/repairs":
		id, err := strconv.ParseInt(q.Get("repairId"), 10, 64)
		if err != nil {
			return nil, errInvalid
		}
		return b.status(q.Get("nodeId"), q.Get("board"), id)
	}
	return nil, errInvalid
}
