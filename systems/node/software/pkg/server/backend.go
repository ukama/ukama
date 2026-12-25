/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io"

	log "github.com/sirupsen/logrus"
	pb "github.com/ukama/ukama/systems/node/software/pb/gen"
	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
	"gorm.io/gorm"
)

var errConflict = errors.New("operation conflict")
var errInvalid = errors.New("invalid request")

// Both reports arrive on the existing Software gRPC server.
func (s *SoftwareServer) StartBackend(conn *gorm.DB, hub string) error {
	if err := conn.AutoMigrate(&db.ManagedUpdate{}, &db.Repair{},
		&db.RepairReceipt{}, &db.ReleaseDigest{}); err != nil {
		return err
	}
	if err := db.MigrateRepairSchema(conn); err != nil {
		return err
	}
	s.hubHost = hub
	s.managed = conn
	go s.runResults(context.Background())
	return nil
}

func decode(data []byte, dst any) error {
	dec := json.NewDecoder(bytes.NewReader(data))
	dec.DisallowUnknownFields()
	if dec.Decode(dst) != nil || dec.Decode(new(any)) != io.EOF {
		return errInvalid
	}
	return nil
}

type reportAck struct {
	OperationId string `json:"operationId,omitempty"`
	RepairId    int64  `json:"repairId,omitempty"`
	Phase       string `json:"phase,omitempty"`
}

func reply(value any) (*pb.ReportResponse, error) {
	data, err := json.Marshal(value)
	if err != nil {
		return nil, status.Error(codes.Internal, "invalid report response")
	}
	return &pb.ReportResponse{Payload: data}, nil
}

func acknowledge(ack reportAck) (*pb.ReportResponse, error) {
	if ack == (reportAck{}) {
		return reply(struct{}{})
	}
	return reply(map[string]reportAck{"ack": ack})
}

// A single health report may contain independent update and repair
// receipts. An older, unknown update must not block a repair receipt.
func (s *SoftwareServer) Results(ctx context.Context,
	req *pb.ReportRequest) (*pb.ReportResponse, error) {

	var ack reportAck
	var report struct {
		Update json.RawMessage `json:"update"`
		Repair *repairResult   `json:"repair"`
	}
	var update struct {
		OperationId string `json:"operationId"`
		Result      string `json:"result"`
		Nonce       string `json:"nonce"`
	}
	var err error

	node := req.GetNodeId()
	board := boardOf(node)
	data := req.GetPayload()
	if board == "" || len(data) > 16384 || decode(data, &report) != nil ||
		(report.Repair == nil && len(report.Update) == 0) {
		return nil, status.Error(codes.InvalidArgument, "invalid report")
	}

	if report.Repair != nil {
		if report.Repair.Phase != "confirmed" {
			return nil, status.Error(codes.InvalidArgument, "invalid phase")
		}
		err = s.saveReceipt(ctx, node, board, report.Repair)
		if err != nil {
			log.Warnf("repair report for %s: %v", node, err)
		} else {
			ack.RepairId = report.Repair.RepairId
			ack.Phase = report.Repair.Phase
		}
	}
	if len(report.Update) == 0 {
		return acknowledge(ack)
	}

	err = json.Unmarshal(report.Update, &update)
	if err == nil && update.Result == "pending" {
		err = s.probe(node, update.OperationId, update.Nonce)
	} else if err == nil {
		err = s.updateResult(node, report.Update)
		if err == nil {
			ack.OperationId = update.OperationId
		}
	}
	if err != nil {
		log.Warnf("update report for %s: %v", node, err)
	}
	return acknowledge(ack)
}
