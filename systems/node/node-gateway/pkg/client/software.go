/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package client

import (
	"context"
	"time"

	"google.golang.org/grpc"
	"google.golang.org/grpc/credentials/insecure"

	log "github.com/sirupsen/logrus"
	pb "github.com/ukama/ukama/systems/node/software/pb/gen"
)

type Software struct {
	conn    *grpc.ClientConn
	client  pb.NodeReportsClient
	timeout time.Duration
}

func NewSoftware(host string, timeout time.Duration) *Software {
	conn, err := grpc.NewClient(host,
		grpc.WithTransportCredentials(insecure.NewCredentials()))
	if err != nil {
		log.Fatalf("Failed to connect to Software Service: %v", err)
	}

	return &Software{
		conn:    conn,
		client:  pb.NewNodeReportsClient(conn),
		timeout: timeout,
	}
}

func (s *Software) Close() {
	if err := s.conn.Close(); err != nil {
		log.Warnf("Failed to close Software connection: %v", err)
	}
}

func (s *Software) Results(ctx context.Context,
	req *pb.ReportRequest) (*pb.ReportResponse, error) {
	ctx, cancel := context.WithTimeout(ctx, s.timeout)
	defer cancel()

	return s.client.Results(ctx, req)
}

func (s *Software) Recovery(ctx context.Context,
	req *pb.ReportRequest) (*pb.ReportResponse, error) {
	ctx, cancel := context.WithTimeout(ctx, s.timeout)
	defer cancel()

	return s.client.Recovery(ctx, req)
}
