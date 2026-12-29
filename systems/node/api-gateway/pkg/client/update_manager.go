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
	pb "github.com/ukama/ukama/systems/node/update-manager/pb/gen"
)

type UpdateManager struct {
	conn    *grpc.ClientConn
	client  pb.UpdateManagerServiceClient
	timeout time.Duration
	host    string
}

func NewUpdateManager(updateManagerHost string, timeout time.Duration) *UpdateManager {
	conn, err := grpc.NewClient(updateManagerHost,
		grpc.WithTransportCredentials(insecure.NewCredentials()))
	if err != nil {
		log.Fatalf("Failed to connect to Update Manager Service: %v", err)
	}
	client := pb.NewUpdateManagerServiceClient(conn)

	return &UpdateManager{
		conn:    conn,
		client:  client,
		timeout: timeout,
		host:    updateManagerHost,
	}
}

func NewUpdateManagerFromClient(mClient pb.UpdateManagerServiceClient) *UpdateManager {
	return &UpdateManager{
		host:    "localhost",
		timeout: 1 * time.Second,
		conn:    nil,
		client:  mClient,
	}
}

func (u *UpdateManager) Close() {
	if u.conn != nil {
		if err := u.conn.Close(); err != nil {
			log.Warnf("Failed to gracefully close connection to Update Manager Service: %v", err)
		}
	}
}

func (u *UpdateManager) SetWindow(req *pb.SetWindowRequest) (*pb.SetWindowResponse, error) {
	ctx, cancel := context.WithTimeout(context.Background(), u.timeout)
	defer cancel()

	return u.client.SetWindow(ctx, req)
}

func (u *UpdateManager) GetWindow(networkId string) (*pb.GetWindowResponse, error) {
	ctx, cancel := context.WithTimeout(context.Background(), u.timeout)
	defer cancel()

	return u.client.GetWindow(ctx, &pb.GetWindowRequest{NetworkId: networkId})
}

func (u *UpdateManager) GetLatestRun(networkId string) (*pb.GetLatestRunResponse, error) {
	ctx, cancel := context.WithTimeout(context.Background(), u.timeout)
	defer cancel()

	return u.client.GetLatestRun(ctx, &pb.GetLatestRunRequest{NetworkId: networkId})
}
