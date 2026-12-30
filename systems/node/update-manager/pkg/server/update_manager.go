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
	"slices"
	"strings"
	"time"

	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
	"google.golang.org/protobuf/types/known/timestamppb"

	"github.com/ukama/ukama/systems/common/grpc"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/node/update-manager/pkg/db"

	log "github.com/sirupsen/logrus"
	pb "github.com/ukama/ukama/systems/node/update-manager/pb/gen"
)

const (
	clockLayout     = "15:04"
	defaultTimezone = "UTC"

	// The watcher runs once an hour, so a shorter duration could pass unseen.
	minDurationMinutes  = 60
	maxDurationMinutes  = 180
	durationStepMinutes = 30
)

type UpdateManagerServer struct {
	pb.UnimplementedUpdateManagerServiceServer
	orgName string
	windows db.WindowRepo
	runs    db.RunRepo
}

func NewUpdateManagerServer(orgName string, windows db.WindowRepo,
	runs db.RunRepo) *UpdateManagerServer {
	return &UpdateManagerServer{
		orgName: orgName,
		windows: windows,
		runs:    runs,
	}
}

func (s *UpdateManagerServer) SetWindow(ctx context.Context,
	req *pb.SetWindowRequest) (*pb.SetWindowResponse, error) {
	log.Infof("Setting update window for network %s: enabled %t, days %v, %s for %d minutes %s",
		req.NetworkId, req.Enabled, req.Days, req.StartTime, req.DurationMinutes, req.Timezone)

	networkId, err := uuid.FromString(req.NetworkId)
	if err != nil {
		return nil, status.Errorf(codes.InvalidArgument,
			"invalid format of network uuid. Error %s", err.Error())
	}

	days, err := windowDays(req.Days)
	if err != nil {
		return nil, err
	}
	if req.Enabled && len(days) == 0 {
		return nil, status.Error(codes.InvalidArgument,
			"at least one day is required to turn updates on")
	}
	if !validClock(req.StartTime) {
		return nil, status.Error(codes.InvalidArgument,
			"start time must be in HH:MM format")
	}
	if !validDuration(req.DurationMinutes) {
		return nil, status.Errorf(codes.InvalidArgument,
			"duration must be %d to %d minutes in steps of %d",
			minDurationMinutes, maxDurationMinutes, durationStepMinutes)
	}

	timezone := req.Timezone
	if timezone == "" {
		timezone = defaultTimezone
	}
	if _, err = time.LoadLocation(timezone); err != nil {
		return nil, status.Errorf(codes.InvalidArgument, "unknown timezone %q", timezone)
	}

	window := &db.Window{
		NetworkId:       networkId,
		Enabled:         req.Enabled,
		Days:            days,
		StartTime:       req.StartTime,
		DurationMinutes: req.DurationMinutes,
		Timezone:        timezone,
	}
	if err = s.windows.Set(window); err != nil {
		log.Errorf("Failed to save update window for network %s: %v", req.NetworkId, err)
		return nil, grpc.StoreErrorToGrpc(err, "window")
	}

	return &pb.SetWindowResponse{Window: dbWindowToPb(window)}, nil
}

func (s *UpdateManagerServer) GetWindow(ctx context.Context,
	req *pb.GetWindowRequest) (*pb.GetWindowResponse, error) {
	networkId, err := uuid.FromString(req.NetworkId)
	if err != nil {
		return nil, status.Errorf(codes.InvalidArgument,
			"invalid format of network uuid. Error %s", err.Error())
	}

	window, err := s.windows.Get(networkId)
	if err != nil {
		return nil, grpc.StoreErrorToGrpc(err, "window")
	}

	return &pb.GetWindowResponse{Window: dbWindowToPb(window)}, nil
}

func (s *UpdateManagerServer) GetLatestRun(ctx context.Context,
	req *pb.GetLatestRunRequest) (*pb.GetLatestRunResponse, error) {
	networkId, err := uuid.FromString(req.NetworkId)
	if err != nil {
		return nil, status.Errorf(codes.InvalidArgument,
			"invalid format of network uuid. Error %s", err.Error())
	}

	run, err := s.runs.GetLatest(networkId)
	if err != nil {
		return nil, grpc.StoreErrorToGrpc(err, "run")
	}

	return &pb.GetLatestRunResponse{Run: dbRunToPb(run)}, nil
}

func windowDays(in []pb.Weekday) ([]int32, error) {
	days := make([]int32, 0, len(in))
	for _, d := range in {
		if d < pb.Weekday_SUNDAY || d > pb.Weekday_SATURDAY {
			return nil, status.Errorf(codes.InvalidArgument, "invalid day %d", d)
		}
		if !slices.Contains(days, int32(d)) {
			days = append(days, int32(d))
		}
	}
	slices.Sort(days)

	return days, nil
}

func validDuration(minutes uint32) bool {
	return minutes >= minDurationMinutes && minutes <= maxDurationMinutes &&
		minutes%durationStepMinutes == 0
}

func validClock(value string) bool {
	_, err := time.Parse(clockLayout, value)
	return err == nil && len(value) == len(clockLayout)
}

func dbWindowToPb(window *db.Window) *pb.Window {
	days := make([]pb.Weekday, 0, len(window.Days))
	for _, d := range window.Days {
		days = append(days, pb.Weekday(d))
	}

	return &pb.Window{
		NetworkId:       window.NetworkId.String(),
		Enabled:         window.Enabled,
		Days:            days,
		StartTime:       window.StartTime,
		DurationMinutes: window.DurationMinutes,
		Timezone:        window.Timezone,
		UpdatedAt:       timestamppb.New(window.UpdatedAt),
	}
}

func dbRunToPb(run *db.Run) *pb.Run {
	byApp := map[string]*pb.AppTasks{}
	apps := []*pb.AppTasks{}
	for _, task := range run.Tasks {
		app, ok := byApp[task.AppName]
		if !ok {
			app = &pb.AppTasks{Name: task.AppName}
			byApp[task.AppName] = app
			apps = append(apps, app)
		}
		switch task.Status {
		case db.TaskPending:
			app.Pending++
		case db.TaskSent:
			app.Sent++
		case db.TaskInProgress:
			app.InProgress++
		case db.TaskDone:
			app.Done++
		case db.TaskFailed:
			app.Failed++
		}
	}
	slices.SortFunc(apps, func(a, b *pb.AppTasks) int {
		return strings.Compare(a.Name, b.Name)
	})

	return &pb.Run{
		Id:          run.Id.String(),
		NetworkId:   run.NetworkId.String(),
		Status:      run.Status.String(),
		WindowStart: timestamppb.New(run.WindowStart),
		WindowEnd:   timestamppb.New(run.WindowEnd),
		CreatedAt:   timestamppb.New(run.CreatedAt),
		UpdatedAt:   timestamppb.New(run.UpdatedAt),
		Apps:        apps,
	}
}
