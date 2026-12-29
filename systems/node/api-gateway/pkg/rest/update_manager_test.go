/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package rest

import (
	"net/http"
	"net/http/httptest"
	"strings"
	"testing"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/mock"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"

	"github.com/ukama/ukama/systems/node/api-gateway/pkg/client"

	cmmocks "github.com/ukama/ukama/systems/common/mocks"
	umpb "github.com/ukama/ukama/systems/node/update-manager/pb/gen"
	ummocks "github.com/ukama/ukama/systems/node/update-manager/pb/gen/mocks"
)

const updateNetworkId = "8f2c1d0e-5b7a-4c3d-9e1f-6a4b2c8d0e17"

func serveUpdateRoute(um *ummocks.UpdateManagerServiceClient, method, path,
	body string) *httptest.ResponseRecorder {
	arc := &cmmocks.AuthClient{}
	arc.On("AuthenticateUser", mock.Anything, mock.Anything).Return(nil)
	r := NewRouter(&Clients{
		UpdateManager: client.NewUpdateManagerFromClient(um),
	}, routerConfig, arc.AuthenticateUser).f.Engine()

	w := httptest.NewRecorder()
	req, _ := http.NewRequest(method, path, strings.NewReader(body))
	req.Header.Set("Content-Type", "application/json")
	r.ServeHTTP(w, req)
	return w
}

func TestPutUpdateWindow(t *testing.T) {
	um := &ummocks.UpdateManagerServiceClient{}
	um.On("SetWindow", mock.Anything, &umpb.SetWindowRequest{
		NetworkId:       updateNetworkId,
		Enabled:         true,
		Days:            []umpb.Weekday{umpb.Weekday_SATURDAY, umpb.Weekday_SUNDAY},
		StartTime:       "01:00",
		DurationMinutes: 180,
		Timezone:        "Asia/Karachi",
	}).Return(&umpb.SetWindowResponse{Window: &umpb.Window{
		NetworkId:       updateNetworkId,
		Enabled:         true,
		Days:            []umpb.Weekday{umpb.Weekday_SUNDAY, umpb.Weekday_SATURDAY},
		StartTime:       "01:00",
		DurationMinutes: 180,
		Timezone:        "Asia/Karachi",
	}}, nil).Once()

	w := serveUpdateRoute(um, "PUT", "/v1/updates/windows/"+updateNetworkId,
		`{"enabled":true,"days":["SATURDAY","SUNDAY"],"start_time":"01:00",`+
			`"duration_minutes":180,"timezone":"Asia/Karachi"}`)

	assert.Equal(t, http.StatusOK, w.Code)
	assert.JSONEq(t, `{"window":{"networkId":"`+updateNetworkId+`","enabled":true,`+
		`"days":["SUNDAY","SATURDAY"],"startTime":"01:00","durationMinutes":180,`+
		`"timezone":"Asia/Karachi","updatedAt":null}}`, w.Body.String())
	um.AssertExpectations(t)
}

func TestPutUpdateWindow_InvalidBody(t *testing.T) {
	tests := []struct {
		name string
		body string
	}{
		{"no enabled", `{"days":["MONDAY"],"start_time":"01:00","duration_minutes":180}`},
		{"enabled with empty days", `{"enabled":true,"days":[],"start_time":"01:00",` +
			`"duration_minutes":180}`},
		{"enabled without days", `{"enabled":true,"start_time":"01:00","duration_minutes":180}`},
		{"disabled with unknown day", `{"enabled":false,"days":["FUNDAY"],` +
			`"start_time":"01:00","duration_minutes":180}`},
		{"unknown day", `{"enabled":true,"days":["FUNDAY"],"start_time":"01:00",` +
			`"duration_minutes":180}`},
		{"day in lower case", `{"enabled":true,"days":["monday"],"start_time":"01:00",` +
			`"duration_minutes":180}`},
		{"no start time", `{"enabled":true,"days":["MONDAY"],"duration_minutes":180}`},
		{"no duration", `{"enabled":true,"days":["MONDAY"],"start_time":"01:00"}`},
		{"not json", `days=MONDAY`},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			um := &ummocks.UpdateManagerServiceClient{}

			w := serveUpdateRoute(um, "PUT", "/v1/updates/windows/"+updateNetworkId, tt.body)

			assert.Equal(t, http.StatusBadRequest, w.Code)
			um.AssertNotCalled(t, "SetWindow", mock.Anything, mock.Anything)
		})
	}
}

func TestPutUpdateWindow_RejectedByService(t *testing.T) {
	um := &ummocks.UpdateManagerServiceClient{}
	um.On("SetWindow", mock.Anything, mock.Anything).
		Return(nil, status.Error(codes.InvalidArgument, "duration must be 60 to 180 minutes in steps of 30")).
		Once()

	w := serveUpdateRoute(um, "PUT", "/v1/updates/windows/"+updateNetworkId,
		`{"enabled":true,"days":["MONDAY"],"start_time":"01:00","duration_minutes":45}`)

	assert.Equal(t, http.StatusBadRequest, w.Code)
	assert.Contains(t, w.Body.String(), "duration must be")
}

func TestPutUpdateWindow_Disabled(t *testing.T) {
	um := &ummocks.UpdateManagerServiceClient{}
	um.On("SetWindow", mock.Anything, &umpb.SetWindowRequest{
		NetworkId:       updateNetworkId,
		Enabled:         false,
		Days:            []umpb.Weekday{umpb.Weekday_SUNDAY},
		StartTime:       "01:00",
		DurationMinutes: 180,
	}).Return(&umpb.SetWindowResponse{Window: &umpb.Window{}}, nil).Once()

	w := serveUpdateRoute(um, "PUT", "/v1/updates/windows/"+updateNetworkId,
		`{"enabled":false,"days":["SUNDAY"],"start_time":"01:00","duration_minutes":180}`)

	assert.Equal(t, http.StatusOK, w.Code)
	um.AssertExpectations(t)
}

func TestPutUpdateWindow_DisabledWithoutDays(t *testing.T) {
	bodies := []string{
		`{"enabled":false,"days":[],"start_time":"01:00","duration_minutes":180}`,
		`{"enabled":false,"start_time":"01:00","duration_minutes":180}`,
	}

	for _, body := range bodies {
		um := &ummocks.UpdateManagerServiceClient{}
		um.On("SetWindow", mock.Anything, mock.MatchedBy(func(req *umpb.SetWindowRequest) bool {
			return !req.Enabled && len(req.Days) == 0
		})).Return(&umpb.SetWindowResponse{Window: &umpb.Window{}}, nil).Once()

		w := serveUpdateRoute(um, "PUT", "/v1/updates/windows/"+updateNetworkId, body)

		assert.Equal(t, http.StatusOK, w.Code)
		um.AssertExpectations(t)
	}
}

func TestPutUpdateWindowHandler_UnknownDay(t *testing.T) {
	um := &ummocks.UpdateManagerServiceClient{}
	r := &Router{clients: &Clients{UpdateManager: client.NewUpdateManagerFromClient(um)}}
	enabled := true

	_, err := r.putUpdateWindowHandler(nil, &SetUpdateWindowRequest{
		NetworkId:       updateNetworkId,
		Enabled:         &enabled,
		Days:            []string{"MONDAY", "FUNDAY"},
		StartTime:       "01:00",
		DurationMinutes: 180,
	})

	assert.Equal(t, codes.InvalidArgument, status.Code(err))
	um.AssertNotCalled(t, "SetWindow", mock.Anything, mock.Anything)
}

func TestPutUpdateWindowHandler_NoEnabled(t *testing.T) {
	um := &ummocks.UpdateManagerServiceClient{}
	r := &Router{clients: &Clients{UpdateManager: client.NewUpdateManagerFromClient(um)}}

	_, err := r.putUpdateWindowHandler(nil, &SetUpdateWindowRequest{
		NetworkId:       updateNetworkId,
		Days:            []string{"MONDAY"},
		StartTime:       "01:00",
		DurationMinutes: 180,
	})

	assert.Equal(t, codes.InvalidArgument, status.Code(err))
	um.AssertNotCalled(t, "SetWindow", mock.Anything, mock.Anything)
}

func TestGetUpdateWindow(t *testing.T) {
	um := &ummocks.UpdateManagerServiceClient{}
	um.On("GetWindow", mock.Anything, &umpb.GetWindowRequest{NetworkId: updateNetworkId}).
		Return(&umpb.GetWindowResponse{Window: &umpb.Window{
			NetworkId:       updateNetworkId,
			Days:            []umpb.Weekday{umpb.Weekday_MONDAY},
			StartTime:       "23:00",
			DurationMinutes: 90,
			Timezone:        "UTC",
		}}, nil).Once()

	w := serveUpdateRoute(um, "GET", "/v1/updates/windows/"+updateNetworkId, "")

	assert.Equal(t, http.StatusOK, w.Code)
	assert.JSONEq(t, `{"window":{"networkId":"`+updateNetworkId+`","enabled":false,`+
		`"days":["MONDAY"],"startTime":"23:00","durationMinutes":90,"timezone":"UTC",`+
		`"updatedAt":null}}`, w.Body.String())
	um.AssertExpectations(t)
}

func TestGetUpdateWindow_NotFound(t *testing.T) {
	um := &ummocks.UpdateManagerServiceClient{}
	um.On("GetWindow", mock.Anything, mock.Anything).
		Return(nil, status.Error(codes.NotFound, "window record not found")).Once()

	w := serveUpdateRoute(um, "GET", "/v1/updates/windows/"+updateNetworkId, "")

	assert.Equal(t, http.StatusNotFound, w.Code)
}

func TestGetLatestUpdateRun(t *testing.T) {
	um := &ummocks.UpdateManagerServiceClient{}
	um.On("GetLatestRun", mock.Anything,
		&umpb.GetLatestRunRequest{NetworkId: updateNetworkId}).
		Return(&umpb.GetLatestRunResponse{Run: &umpb.Run{
			Id:        "run-1",
			NetworkId: updateNetworkId,
			Status:    "updating",
			Apps: []*umpb.AppTasks{
				{Name: "gpsd", Done: 2},
				{Name: "meshd", Pending: 1, InProgress: 1},
			},
		}}, nil).Once()

	w := serveUpdateRoute(um, "GET", "/v1/updates/runs/"+updateNetworkId, "")

	assert.Equal(t, http.StatusOK, w.Code)
	assert.JSONEq(t, `{"run":{"id":"run-1","networkId":"`+updateNetworkId+`",`+
		`"status":"updating","windowStart":null,"windowEnd":null,"createdAt":null,`+
		`"updatedAt":null,"apps":[`+
		`{"name":"gpsd","pending":0,"sent":0,"inProgress":0,"done":2,"failed":0},`+
		`{"name":"meshd","pending":1,"sent":0,"inProgress":1,"done":0,"failed":0}]}}`,
		w.Body.String())
	um.AssertExpectations(t)
}

func TestGetLatestUpdateRun_NotFound(t *testing.T) {
	um := &ummocks.UpdateManagerServiceClient{}
	um.On("GetLatestRun", mock.Anything, mock.Anything).
		Return(nil, status.Error(codes.NotFound, "run record not found")).Once()

	w := serveUpdateRoute(um, "GET", "/v1/updates/runs/"+updateNetworkId, "")

	assert.Equal(t, http.StatusNotFound, w.Code)
}
