//go:build integration
// +build integration

/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package integration

import (
	"context"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/require"
	"google.golang.org/grpc"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/credentials/insecure"
	"google.golang.org/grpc/status"

	"github.com/ukama/ukama/systems/common/uuid"

	rconf "github.com/num30/config"
	log "github.com/sirupsen/logrus"
	pb "github.com/ukama/ukama/systems/node/update-manager/pb/gen"
)

var tConfig *TestConfig

type TestConfig struct {
	ServiceHost string `default:"localhost:9090"`
}

func init() {
	tConfig = &TestConfig{}

	if err := rconf.NewConfReader("integration").Read(tConfig); err != nil {
		log.Fatalf("Failed to read config: %v", err)
	}
}

func newClient(t *testing.T) pb.UpdateManagerServiceClient {
	t.Helper()

	conn, err := grpc.NewClient(tConfig.ServiceHost,
		grpc.WithTransportCredentials(insecure.NewCredentials()))
	require.NoError(t, err)

	t.Cleanup(func() {
		assert.NoError(t, conn.Close())
	})

	return pb.NewUpdateManagerServiceClient(conn)
}

func newContext(t *testing.T) context.Context {
	t.Helper()

	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	t.Cleanup(cancel)

	return ctx
}

func TestWindow(t *testing.T) {
	c := newClient(t)
	ctx := newContext(t)
	networkId := uuid.NewV4().String()

	_, err := c.GetWindow(ctx, &pb.GetWindowRequest{NetworkId: networkId})
	assert.Equal(t, codes.NotFound, status.Code(err))

	set, err := c.SetWindow(ctx, &pb.SetWindowRequest{
		NetworkId:       networkId,
		Enabled:         true,
		Days:            []pb.Weekday{pb.Weekday_SATURDAY, pb.Weekday_MONDAY},
		StartTime:       "01:00",
		DurationMinutes: 180,
		Timezone:        "Asia/Karachi",
	})
	require.NoError(t, err)
	assert.Equal(t, []pb.Weekday{pb.Weekday_MONDAY, pb.Weekday_SATURDAY}, set.Window.Days)

	_, err = c.SetWindow(ctx, &pb.SetWindowRequest{
		NetworkId:       networkId,
		Enabled:         false,
		Days:            []pb.Weekday{pb.Weekday_SUNDAY},
		StartTime:       "23:00",
		DurationMinutes: 90,
	})
	require.NoError(t, err)

	got, err := c.GetWindow(ctx, &pb.GetWindowRequest{NetworkId: networkId})
	require.NoError(t, err)
	assert.Equal(t, networkId, got.Window.NetworkId)
	assert.False(t, got.Window.Enabled)
	assert.Equal(t, []pb.Weekday{pb.Weekday_SUNDAY}, got.Window.Days)
	assert.Equal(t, "23:00", got.Window.StartTime)
	assert.Equal(t, uint32(90), got.Window.DurationMinutes)
	assert.Equal(t, "UTC", got.Window.Timezone)

	_, err = c.SetWindow(ctx, &pb.SetWindowRequest{
		NetworkId:       networkId,
		Days:            []pb.Weekday{pb.Weekday_SUNDAY},
		StartTime:       "25:00",
		DurationMinutes: 60,
	})
	assert.Equal(t, codes.InvalidArgument, status.Code(err))
}

func TestLatestRun(t *testing.T) {
	c := newClient(t)
	ctx := newContext(t)

	_, err := c.GetLatestRun(ctx, &pb.GetLatestRunRequest{NetworkId: uuid.NewV4().String()})
	assert.Equal(t, codes.NotFound, status.Code(err))

	_, err = c.GetLatestRun(ctx, &pb.GetLatestRunRequest{NetworkId: "not-a-uuid"})
	assert.Equal(t, codes.InvalidArgument, status.Code(err))
}
