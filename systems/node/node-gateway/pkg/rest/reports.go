/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package rest

import (
	"context"
	"encoding/json"

	"github.com/gin-gonic/gin"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"

	"github.com/ukama/ukama/systems/common/ukama"
	pb "github.com/ukama/ukama/systems/node/software/pb/gen"
)

type software interface {
	Results(context.Context, *pb.ReportRequest) (*pb.ReportResponse, error)
	Recovery(context.Context, *pb.ReportRequest) (*pb.ReportResponse, error)
}

type ReportAck struct {
	OperationId string `json:"operationId,omitempty"`
	RepairId    int64  `json:"repairId,omitempty"`
	Phase       string `json:"phase,omitempty"`
}

type HealthReportResponse struct {
	ReportId string     `json:"reportId"`
	Ack      *ReportAck `json:"ack,omitempty"`
}

type RepairResult struct {
	RepairId int64  `json:"repairId"`
	Phase    string `json:"phase"`
	Reason   string `json:"reason,omitempty"`
}

// Describe the check-in to OpenAPI. Software validates the original JSON.
type RecoveryReportInput struct {
	NodeId       string        `path:"node_id" example:"{{NodeId}}"`
	Board        string        `json:"board" example:"com"`
	Mode         string        `json:"mode" example:"recovery"`
	Reason       string        `json:"reason" example:"boot-failed"`
	Release      string        `json:"release" example:"1.0"`
	LastRepairId int64         `json:"lastRepairId" example:"12"`
	Result       *RepairResult `json:"result,omitempty"`
}

// An idle check-in returns {}. A repair job has no outer envelope.
type RecoveryResponse struct {
	Ack      *ReportAck `json:"ack,omitempty"`
	RepairId int64      `json:"repairId,omitempty"`
	NodeId   string     `json:"nodeId,omitempty"`
	Board    string     `json:"board,omitempty"`
	Kind     string     `json:"kind,omitempty"`
	App      string     `json:"app,omitempty"`
	Space    string     `json:"space,omitempty"`
	Tag      string     `json:"tag,omitempty"`
	Release  string     `json:"release,omitempty"`
	URL      string     `json:"url,omitempty"`
	SHA256   string     `json:"sha256,omitempty"`
	Size     int64      `json:"size,omitempty"`
}

// An unavailable Software service must not drop a stored health report.
// Without an explicit acknowledgement Lookout retries the pending result.
func (r *Router) reportResults(ctx context.Context, node string,
	payload []byte) *ReportAck {
	var results struct {
		Update json.RawMessage `json:"update,omitempty"`
		Repair json.RawMessage `json:"repair,omitempty"`
	}
	var reply struct {
		Ack *ReportAck `json:"ack"`
	}

	if r.clients.Software == nil || json.Unmarshal(payload, &results) != nil {
		return nil
	}
	if len(results.Update) == 0 && len(results.Repair) == 0 {
		return nil
	}

	data, err := json.Marshal(results)
	if err != nil {
		return nil
	}
	resp, err := r.clients.Software.Results(ctx, &pb.ReportRequest{
		NodeId:  node,
		Payload: data,
	})
	if err != nil {
		r.logger.Warnf("Cannot record results for %s: %v", node, err)
		return nil
	}
	if json.Unmarshal(resp.GetPayload(), &reply) != nil {
		r.logger.Warnf("Invalid result acknowledgement for %s", node)
		return nil
	}
	return reply.Ack
}

func (r *Router) postRecoveryHandler(c *gin.Context,
	req *NodeReportRequest) (*RecoveryResponse, error) {
	var reply RecoveryResponse

	node, err := ukama.ValidateNodeId(req.NodeId)
	if err != nil {
		return nil, status.Error(codes.InvalidArgument, "invalid node ID")
	}
	if r.clients.Software == nil {
		return nil, status.Error(codes.Unavailable, "software unavailable")
	}

	resp, err := r.clients.Software.Recovery(c.Request.Context(),
		&pb.ReportRequest{
			NodeId:  node.StringLowercase(),
			Payload: req.PayloadBytes(),
		})
	if err != nil {
		return nil, err
	}
	if json.Unmarshal(resp.GetPayload(), &reply) != nil {
		return nil, status.Error(codes.Internal, "invalid recovery response")
	}
	return &reply, nil
}
