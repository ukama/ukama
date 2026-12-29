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
	"errors"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/mock"
	"github.com/stretchr/testify/require"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/node/update-manager/mocks"
	"github.com/ukama/ukama/systems/node/update-manager/pkg/db"

	pb "github.com/ukama/ukama/systems/node/update-manager/pb/gen"
)

const testOrg = "test-org"

func windowRequest() *pb.SetWindowRequest {
	return &pb.SetWindowRequest{
		NetworkId: uuid.NewV4().String(),
		Enabled:   true,
		Days:      []pb.Weekday{pb.Weekday_WEDNESDAY, pb.Weekday_MONDAY, pb.Weekday_MONDAY},
		StartTime: "01:00",
		EndTime:   "04:00",
		Timezone:  "Asia/Karachi",
	}
}

func TestSetWindow_Success(t *testing.T) {
	repo := &mocks.WindowRepo{}
	req := windowRequest()
	saved := time.Now()

	repo.On("Set", mock.MatchedBy(func(w *db.Window) bool {
		return w.NetworkId.String() == req.NetworkId && w.Enabled &&
			assert.ObjectsAreEqual([]int32{1, 3}, w.Days) &&
			w.StartTime == "01:00" && w.EndTime == "04:00" &&
			w.Timezone == "Asia/Karachi"
	})).Run(func(args mock.Arguments) {
		args.Get(0).(*db.Window).UpdatedAt = saved
	}).Return(nil).Once()

	resp, err := NewUpdateManagerServer(testOrg, repo).SetWindow(context.TODO(), req)

	require.NoError(t, err)
	assert.Equal(t, req.NetworkId, resp.Window.NetworkId)
	assert.True(t, resp.Window.Enabled)
	assert.Equal(t, []pb.Weekday{pb.Weekday_MONDAY, pb.Weekday_WEDNESDAY}, resp.Window.Days)
	assert.Equal(t, "01:00", resp.Window.StartTime)
	assert.Equal(t, "04:00", resp.Window.EndTime)
	assert.Equal(t, "Asia/Karachi", resp.Window.Timezone)
	assert.True(t, saved.Equal(resp.Window.UpdatedAt.AsTime()))
	repo.AssertExpectations(t)
}

func TestSetWindow_DefaultsToUTC(t *testing.T) {
	repo := &mocks.WindowRepo{}
	req := windowRequest()
	req.Timezone = ""

	repo.On("Set", mock.MatchedBy(func(w *db.Window) bool {
		return w.Timezone == "UTC"
	})).Return(nil).Once()

	resp, err := NewUpdateManagerServer(testOrg, repo).SetWindow(context.TODO(), req)

	require.NoError(t, err)
	assert.Equal(t, "UTC", resp.Window.Timezone)
	repo.AssertExpectations(t)
}

func TestSetWindow_AcceptsWindowOverMidnight(t *testing.T) {
	repo := &mocks.WindowRepo{}
	req := windowRequest()
	req.StartTime = "23:00"
	req.EndTime = "02:00"

	repo.On("Set", mock.Anything).Return(nil).Once()

	_, err := NewUpdateManagerServer(testOrg, repo).SetWindow(context.TODO(), req)

	assert.NoError(t, err)
	repo.AssertExpectations(t)
}

func TestSetWindow_InvalidRequest(t *testing.T) {
	tests := []struct {
		name   string
		change func(req *pb.SetWindowRequest)
	}{
		{"network id", func(req *pb.SetWindowRequest) { req.NetworkId = "not-a-uuid" }},
		{"no days", func(req *pb.SetWindowRequest) { req.Days = nil }},
		{"unknown day", func(req *pb.SetWindowRequest) { req.Days = []pb.Weekday{7} }},
		{"start format", func(req *pb.SetWindowRequest) { req.StartTime = "1:00" }},
		{"end out of range", func(req *pb.SetWindowRequest) { req.EndTime = "24:00" }},
		{"empty start", func(req *pb.SetWindowRequest) { req.StartTime = "" }},
		{"same start and end", func(req *pb.SetWindowRequest) { req.EndTime = req.StartTime }},
		{"timezone", func(req *pb.SetWindowRequest) { req.Timezone = "Mars/Olympus" }},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			repo := &mocks.WindowRepo{}
			req := windowRequest()
			tt.change(req)

			_, err := NewUpdateManagerServer(testOrg, repo).SetWindow(context.TODO(), req)

			assert.Equal(t, codes.InvalidArgument, status.Code(err))
			repo.AssertNotCalled(t, "Set", mock.Anything)
		})
	}
}

func TestSetWindow_StoreFailure(t *testing.T) {
	repo := &mocks.WindowRepo{}
	repo.On("Set", mock.Anything).Return(errors.New("database unavailable")).Once()

	_, err := NewUpdateManagerServer(testOrg, repo).SetWindow(context.TODO(),
		windowRequest())

	assert.Equal(t, codes.Internal, status.Code(err))
	repo.AssertExpectations(t)
}

func TestGetWindow_Success(t *testing.T) {
	repo := &mocks.WindowRepo{}
	networkId := uuid.NewV4()
	window := &db.Window{
		NetworkId: networkId,
		Enabled:   false,
		Days:      []int32{0, 6},
		StartTime: "22:30",
		EndTime:   "23:30",
		Timezone:  "UTC",
		UpdatedAt: time.Now(),
	}
	repo.On("Get", networkId).Return(window, nil).Once()

	resp, err := NewUpdateManagerServer(testOrg, repo).GetWindow(context.TODO(),
		&pb.GetWindowRequest{NetworkId: networkId.String()})

	require.NoError(t, err)
	assert.Equal(t, networkId.String(), resp.Window.NetworkId)
	assert.False(t, resp.Window.Enabled)
	assert.Equal(t, []pb.Weekday{pb.Weekday_SUNDAY, pb.Weekday_SATURDAY}, resp.Window.Days)
	assert.Equal(t, "22:30", resp.Window.StartTime)
	assert.Equal(t, "23:30", resp.Window.EndTime)
	repo.AssertExpectations(t)
}

func TestGetWindow_NotFound(t *testing.T) {
	repo := &mocks.WindowRepo{}
	networkId := uuid.NewV4()
	repo.On("Get", networkId).Return(nil, gorm.ErrRecordNotFound).Once()

	_, err := NewUpdateManagerServer(testOrg, repo).GetWindow(context.TODO(),
		&pb.GetWindowRequest{NetworkId: networkId.String()})

	assert.Equal(t, codes.NotFound, status.Code(err))
	repo.AssertExpectations(t)
}

func TestGetWindow_InvalidNetworkId(t *testing.T) {
	repo := &mocks.WindowRepo{}

	_, err := NewUpdateManagerServer(testOrg, repo).GetWindow(context.TODO(),
		&pb.GetWindowRequest{NetworkId: "not-a-uuid"})

	assert.Equal(t, codes.InvalidArgument, status.Code(err))
	repo.AssertNotCalled(t, "Get", mock.Anything)
}
