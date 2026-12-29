/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package client_test

import (
	"errors"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/mock"
	"github.com/stretchr/testify/require"

	"github.com/ukama/ukama/systems/node/api-gateway/pkg/client"

	pb "github.com/ukama/ukama/systems/node/update-manager/pb/gen"
	"github.com/ukama/ukama/systems/node/update-manager/pb/gen/mocks"
)

const updateNetwork = "8f2c1d0e-5b7a-4c3d-9e1f-6a4b2c8d0e17"

func TestUpdateManager_SetWindow(t *testing.T) {
	svc := &mocks.UpdateManagerServiceClient{}
	req := &pb.SetWindowRequest{NetworkId: updateNetwork, Enabled: true,
		Days: []pb.Weekday{pb.Weekday_MONDAY}, StartTime: "01:00", DurationMinutes: 180}
	want := &pb.SetWindowResponse{Window: &pb.Window{NetworkId: updateNetwork}}
	svc.On("SetWindow", mock.Anything, req).Return(want, nil).Once()

	got, err := client.NewUpdateManagerFromClient(svc).SetWindow(req)

	require.NoError(t, err)
	assert.Same(t, want, got)
	svc.AssertExpectations(t)
}

func TestUpdateManager_GetWindow(t *testing.T) {
	svc := &mocks.UpdateManagerServiceClient{}
	want := &pb.GetWindowResponse{Window: &pb.Window{NetworkId: updateNetwork}}
	svc.On("GetWindow", mock.Anything, &pb.GetWindowRequest{NetworkId: updateNetwork}).
		Return(want, nil).Once()
	svc.On("GetWindow", mock.Anything, mock.Anything).
		Return(nil, errors.New("unavailable")).Once()
	um := client.NewUpdateManagerFromClient(svc)

	got, err := um.GetWindow(updateNetwork)
	require.NoError(t, err)
	assert.Same(t, want, got)

	_, err = um.GetWindow(updateNetwork)
	assert.Error(t, err)
	svc.AssertExpectations(t)
}

func TestUpdateManager_GetLatestRun(t *testing.T) {
	svc := &mocks.UpdateManagerServiceClient{}
	want := &pb.GetLatestRunResponse{Run: &pb.Run{Id: "run-1", Status: "done"}}
	svc.On("GetLatestRun", mock.Anything, &pb.GetLatestRunRequest{NetworkId: updateNetwork}).
		Return(want, nil).Once()

	got, err := client.NewUpdateManagerFromClient(svc).GetLatestRun(updateNetwork)

	require.NoError(t, err)
	assert.Same(t, want, got)
	svc.AssertExpectations(t)
}

func TestUpdateManager_Close(t *testing.T) {
	client.NewUpdateManager("localhost:9090", time.Second).Close()
	client.NewUpdateManagerFromClient(&mocks.UpdateManagerServiceClient{}).Close()
}
