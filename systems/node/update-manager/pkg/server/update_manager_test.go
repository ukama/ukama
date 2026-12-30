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
		NetworkId:       uuid.NewV4().String(),
		Enabled:         true,
		Days:            []pb.Weekday{pb.Weekday_WEDNESDAY, pb.Weekday_MONDAY, pb.Weekday_MONDAY},
		StartTime:       "01:00",
		DurationMinutes: 180,
		Timezone:        "Asia/Karachi",
	}
}

func TestSetWindow_Success(t *testing.T) {
	repo := &mocks.WindowRepo{}
	req := windowRequest()
	saved := time.Now()

	repo.On("Set", mock.MatchedBy(func(w *db.Window) bool {
		return w.NetworkId.String() == req.NetworkId && w.Enabled &&
			assert.ObjectsAreEqual([]int32{1, 3}, w.Days) &&
			w.StartTime == "01:00" && w.DurationMinutes == 180 &&
			w.Timezone == "Asia/Karachi"
	})).Run(func(args mock.Arguments) {
		args.Get(0).(*db.Window).UpdatedAt = saved
	}).Return(nil).Once()

	resp, err := NewUpdateManagerServer(testOrg, repo, nil).SetWindow(context.TODO(), req)

	require.NoError(t, err)
	assert.Equal(t, req.NetworkId, resp.Window.NetworkId)
	assert.True(t, resp.Window.Enabled)
	assert.Equal(t, []pb.Weekday{pb.Weekday_MONDAY, pb.Weekday_WEDNESDAY}, resp.Window.Days)
	assert.Equal(t, "01:00", resp.Window.StartTime)
	assert.Equal(t, uint32(180), resp.Window.DurationMinutes)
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

	resp, err := NewUpdateManagerServer(testOrg, repo, nil).SetWindow(context.TODO(), req)

	require.NoError(t, err)
	assert.Equal(t, "UTC", resp.Window.Timezone)
	repo.AssertExpectations(t)
}

func TestSetWindow_AcceptsEveryDuration(t *testing.T) {
	for _, minutes := range []uint32{60, 90, 120, 150, 180} {
		repo := &mocks.WindowRepo{}
		req := windowRequest()
		req.DurationMinutes = minutes

		repo.On("Set", mock.MatchedBy(func(w *db.Window) bool {
			return w.DurationMinutes == minutes
		})).Return(nil).Once()

		_, err := NewUpdateManagerServer(testOrg, repo, nil).SetWindow(context.TODO(), req)

		assert.NoError(t, err)
		repo.AssertExpectations(t)
	}
}

func TestSetWindow_DisabledWithoutDays(t *testing.T) {
	repo := &mocks.WindowRepo{}
	req := windowRequest()
	req.Enabled = false
	req.Days = nil

	repo.On("Set", mock.MatchedBy(func(w *db.Window) bool {
		return !w.Enabled && w.Days != nil && len(w.Days) == 0
	})).Return(nil).Once()

	resp, err := NewUpdateManagerServer(testOrg, repo, nil).SetWindow(context.TODO(), req)

	require.NoError(t, err)
	assert.False(t, resp.Window.Enabled)
	assert.Empty(t, resp.Window.Days)
	repo.AssertExpectations(t)
}

func TestSetWindow_InvalidRequest(t *testing.T) {
	tests := []struct {
		name   string
		change func(req *pb.SetWindowRequest)
	}{
		{"network id", func(req *pb.SetWindowRequest) { req.NetworkId = "not-a-uuid" }},
		{"enabled without days", func(req *pb.SetWindowRequest) { req.Days = nil }},
		{"unknown day", func(req *pb.SetWindowRequest) { req.Days = []pb.Weekday{7} }},
		{"start format", func(req *pb.SetWindowRequest) { req.StartTime = "1:00" }},
		{"start out of range", func(req *pb.SetWindowRequest) { req.StartTime = "24:00" }},
		{"empty start", func(req *pb.SetWindowRequest) { req.StartTime = "" }},
		{"no duration", func(req *pb.SetWindowRequest) { req.DurationMinutes = 0 }},
		{"duration too short", func(req *pb.SetWindowRequest) { req.DurationMinutes = 30 }},
		{"duration too long", func(req *pb.SetWindowRequest) { req.DurationMinutes = 210 }},
		{"duration off the step", func(req *pb.SetWindowRequest) { req.DurationMinutes = 100 }},
		{"timezone", func(req *pb.SetWindowRequest) { req.Timezone = "Mars/Olympus" }},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			repo := &mocks.WindowRepo{}
			req := windowRequest()
			tt.change(req)

			_, err := NewUpdateManagerServer(testOrg, repo, nil).SetWindow(context.TODO(), req)

			assert.Equal(t, codes.InvalidArgument, status.Code(err))
			repo.AssertNotCalled(t, "Set", mock.Anything)
		})
	}
}

func TestSetWindow_StoreFailure(t *testing.T) {
	repo := &mocks.WindowRepo{}
	repo.On("Set", mock.Anything).Return(errors.New("database unavailable")).Once()

	_, err := NewUpdateManagerServer(testOrg, repo, nil).SetWindow(context.TODO(),
		windowRequest())

	assert.Equal(t, codes.Internal, status.Code(err))
	repo.AssertExpectations(t)
}

func TestGetWindow_Success(t *testing.T) {
	repo := &mocks.WindowRepo{}
	networkId := uuid.NewV4()
	window := &db.Window{
		NetworkId:       networkId,
		Enabled:         false,
		Days:            []int32{0, 6},
		StartTime:       "22:30",
		DurationMinutes: 90,
		Timezone:        "UTC",
		UpdatedAt:       time.Now(),
	}
	repo.On("Get", networkId).Return(window, nil).Once()

	resp, err := NewUpdateManagerServer(testOrg, repo, nil).GetWindow(context.TODO(),
		&pb.GetWindowRequest{NetworkId: networkId.String()})

	require.NoError(t, err)
	assert.Equal(t, networkId.String(), resp.Window.NetworkId)
	assert.False(t, resp.Window.Enabled)
	assert.Equal(t, []pb.Weekday{pb.Weekday_SUNDAY, pb.Weekday_SATURDAY}, resp.Window.Days)
	assert.Equal(t, "22:30", resp.Window.StartTime)
	assert.Equal(t, uint32(90), resp.Window.DurationMinutes)
	repo.AssertExpectations(t)
}

func TestGetWindow_NotFound(t *testing.T) {
	repo := &mocks.WindowRepo{}
	networkId := uuid.NewV4()
	repo.On("Get", networkId).Return(nil, gorm.ErrRecordNotFound).Once()

	_, err := NewUpdateManagerServer(testOrg, repo, nil).GetWindow(context.TODO(),
		&pb.GetWindowRequest{NetworkId: networkId.String()})

	assert.Equal(t, codes.NotFound, status.Code(err))
	repo.AssertExpectations(t)
}

func TestGetWindow_InvalidNetworkId(t *testing.T) {
	repo := &mocks.WindowRepo{}

	_, err := NewUpdateManagerServer(testOrg, repo, nil).GetWindow(context.TODO(),
		&pb.GetWindowRequest{NetworkId: "not-a-uuid"})

	assert.Equal(t, codes.InvalidArgument, status.Code(err))
	repo.AssertNotCalled(t, "Get", mock.Anything)
}

func TestGetLatestRun_CountsTasksPerApp(t *testing.T) {
	repo := &mocks.RunRepo{}
	networkId := uuid.NewV4()
	start := time.Date(2026, time.December, 28, 1, 0, 0, 0, time.UTC)
	task := func(app string, st db.TaskStatus) db.Task {
		return db.Task{Id: uuid.NewV4(), AppName: app, Status: st}
	}
	run := &db.Run{
		Id:          uuid.NewV4(),
		NetworkId:   networkId,
		WindowStart: start,
		WindowEnd:   start.Add(3 * time.Hour),
		Status:      db.RunUpdating,
		CreatedAt:   start.Add(time.Minute),
		UpdatedAt:   start.Add(10 * time.Minute),
		Tasks: []db.Task{
			task("meshd", db.TaskPending),
			task("gpsd", db.TaskDone),
			task("meshd", db.TaskSent),
			task("gpsd", db.TaskFailed),
			task("meshd", db.TaskInProgress),
			task("gpsd", db.TaskDone),
		},
	}
	repo.On("GetLatest", networkId).Return(run, nil).Once()

	resp, err := NewUpdateManagerServer(testOrg, nil, repo).GetLatestRun(context.TODO(),
		&pb.GetLatestRunRequest{NetworkId: networkId.String()})

	require.NoError(t, err)
	assert.Equal(t, run.Id.String(), resp.Run.Id)
	assert.Equal(t, networkId.String(), resp.Run.NetworkId)
	assert.Equal(t, "updating", resp.Run.Status)
	assert.True(t, start.Equal(resp.Run.WindowStart.AsTime()))
	assert.True(t, run.WindowEnd.Equal(resp.Run.WindowEnd.AsTime()))
	assert.True(t, run.CreatedAt.Equal(resp.Run.CreatedAt.AsTime()))
	assert.True(t, run.UpdatedAt.Equal(resp.Run.UpdatedAt.AsTime()))
	require.Len(t, resp.Run.Apps, 2)
	gpsd, meshd := resp.Run.Apps[0], resp.Run.Apps[1]
	assert.Equal(t, "gpsd", gpsd.Name)
	assert.Equal(t, []uint32{0, 0, 0, 2, 1}, []uint32{gpsd.Pending, gpsd.Sent,
		gpsd.InProgress, gpsd.Done, gpsd.Failed})
	assert.Equal(t, "meshd", meshd.Name)
	assert.Equal(t, []uint32{1, 1, 1, 0, 0}, []uint32{meshd.Pending, meshd.Sent,
		meshd.InProgress, meshd.Done, meshd.Failed})
	repo.AssertExpectations(t)
}

func TestGetLatestRun_RunWithoutTasks(t *testing.T) {
	repo := &mocks.RunRepo{}
	networkId := uuid.NewV4()
	repo.On("GetLatest", networkId).Return(&db.Run{Id: uuid.NewV4(), NetworkId: networkId,
		Status: db.RunNotStarted}, nil).Once()

	resp, err := NewUpdateManagerServer(testOrg, nil, repo).GetLatestRun(context.TODO(),
		&pb.GetLatestRunRequest{NetworkId: networkId.String()})

	require.NoError(t, err)
	assert.Equal(t, "not_started", resp.Run.Status)
	assert.Empty(t, resp.Run.Apps)
}

func TestGetLatestRun_NotFound(t *testing.T) {
	repo := &mocks.RunRepo{}
	networkId := uuid.NewV4()
	repo.On("GetLatest", networkId).Return(nil, gorm.ErrRecordNotFound).Once()

	_, err := NewUpdateManagerServer(testOrg, nil, repo).GetLatestRun(context.TODO(),
		&pb.GetLatestRunRequest{NetworkId: networkId.String()})

	assert.Equal(t, codes.NotFound, status.Code(err))
}

func TestGetLatestRun_StoreError(t *testing.T) {
	repo := &mocks.RunRepo{}
	networkId := uuid.NewV4()
	repo.On("GetLatest", networkId).Return(nil, errors.New("db down")).Once()

	_, err := NewUpdateManagerServer(testOrg, nil, repo).GetLatestRun(context.TODO(),
		&pb.GetLatestRunRequest{NetworkId: networkId.String()})

	assert.Equal(t, codes.Internal, status.Code(err))
}

func TestGetLatestRun_InvalidNetworkId(t *testing.T) {
	repo := &mocks.RunRepo{}

	_, err := NewUpdateManagerServer(testOrg, nil, repo).GetLatestRun(context.TODO(),
		&pb.GetLatestRunRequest{NetworkId: "not-a-uuid"})

	assert.Equal(t, codes.InvalidArgument, status.Code(err))
	repo.AssertNotCalled(t, "GetLatest", mock.Anything)
}
