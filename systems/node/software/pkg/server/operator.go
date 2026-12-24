/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"context"
	"encoding/json"
	"net/url"
	"strconv"

	pb "github.com/ukama/ukama/systems/node/software/pb/gen"
	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
	"gorm.io/gorm"
	"gorm.io/gorm/clause"
)

func (s *SoftwareServer) releaseDigest(node, name, tag string) (string, error) {
	var pin db.ReleaseDigest

	err := s.managed.Where("node_id = ? AND name = ? AND tag = ?",
		node, name, tag).Take(&pin).Error
	return pin.SHA256, err
}

// A retry cannot change the digest of an existing tag.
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

// Promotion changes the desired release across the lab organization.
// Keep it separate from starting a single node's update.
func (b *backend) promote(ctx context.Context, data []byte) ([]byte, error) {
	var req struct {
		Name string `json:"name"`
		Tag  string `json:"tag"`
	}

	if decode(data, &req) != nil || !token.MatchString(req.Name) ||
		!exactTag(req.Tag) {
		return nil, errInvalid
	}
	resp, err := b.PromoteRelease(ctx, &pb.PromoteReleaseRequest{
		Name: req.Name, Version: req.Tag, Type: "app",
	})
	if status.Code(err) == codes.NotFound {
		return nil, gorm.ErrRecordNotFound
	}
	if err != nil {
		return nil, err
	}
	return json.Marshal(map[string]string{
		"name": resp.Name, "tag": resp.DesiredVersion,
	})
}

// Use the normal managed update path, including release and operation checks.
func (b *backend) start(ctx context.Context, data []byte) ([]byte, error) {
	var req struct {
		NodeId string `json:"nodeId"`
		Name   string `json:"name"`
		Tag    string `json:"tag"`
	}

	if decode(data, &req) != nil || boardOf(req.NodeId) == "" ||
		!token.MatchString(req.Name) || !exactTag(req.Tag) {
		return nil, errInvalid
	}
	resp, err := b.UpdateSoftware(ctx, &pb.UpdateSoftwareRequest{
		NodeId: req.NodeId, Name: req.Name, Tag: req.Tag,
	})
	if err != nil {
		switch status.Code(err) {
		case codes.InvalidArgument:
			return nil, errInvalid
		case codes.AlreadyExists, codes.FailedPrecondition:
			return nil, errConflict
		}
		return nil, err
	}
	return json.Marshal(map[string]string{
		"operationId": resp.OperationId, "status": resp.Status,
	})
}

func (b *backend) operator(ctx context.Context, route string, data []byte,
	q url.Values) ([]byte, error) {

	var req repairRequest

	switch route {
	case "POST /v1/updates/digest":
		return data, b.pin(data)
	case "POST /v1/updates/promote":
		return b.promote(ctx, data)
	case "POST /v1/updates/start":
		return b.start(ctx, data)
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
