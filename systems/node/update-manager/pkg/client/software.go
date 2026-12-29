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
	upb "github.com/ukama/ukama/systems/common/pb/gen/ukama"
	pb "github.com/ukama/ukama/systems/node/software/pb/gen"
)

type Software interface {
	List(nodeId string, status upb.SoftwareStatus, app string) ([]*pb.Software, error)
	Update(nodeId, app, version, lockId string, lockToken uint64) error
	Close()
}

type software struct {
	conn    *grpc.ClientConn
	client  pb.SoftwareServiceClient
	timeout time.Duration
}

func NewSoftware(host string, timeout time.Duration) Software {
	conn, err := grpc.NewClient(host,
		grpc.WithTransportCredentials(insecure.NewCredentials()))
	if err != nil {
		log.Fatalf("Failed to connect to software service at %s: %v", host, err)
	}
	return &software{
		conn:    conn,
		client:  pb.NewSoftwareServiceClient(conn),
		timeout: timeout,
	}
}

func NewSoftwareFromClient(client pb.SoftwareServiceClient, timeout time.Duration) Software {
	return &software{client: client, timeout: timeout}
}

func (s *software) List(nodeId string, status upb.SoftwareStatus,
	app string) ([]*pb.Software, error) {
	ctx, cancel := context.WithTimeout(context.Background(), s.timeout)
	defer cancel()

	resp, err := s.client.GetSoftwareList(ctx, &pb.GetSoftwareListRequest{
		NodeId:  nodeId,
		Status:  status,
		AppName: app,
	})
	if err != nil {
		return nil, err
	}
	return resp.Software, nil
}

func (s *software) Update(nodeId, app, version, lockId string, lockToken uint64) error {
	ctx, cancel := context.WithTimeout(context.Background(), s.timeout)
	defer cancel()

	_, err := s.client.UpdateSoftware(ctx, &pb.UpdateSoftwareRequest{
		NodeId:       nodeId,
		Name:         app,
		Tag:          version,
		OperationId:  lockId,
		FencingToken: lockToken,
	})
	return err
}

func (s *software) Close() {
	if s.conn == nil {
		return
	}
	if err := s.conn.Close(); err != nil {
		log.Warnf("Failed to close connection to software service: %v", err)
	}
}
