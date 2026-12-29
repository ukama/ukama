/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package client

import (
	"errors"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"github.com/stretchr/testify/mock"
	"github.com/stretchr/testify/require"

	upb "github.com/ukama/ukama/systems/common/pb/gen/ukama"
	pb "github.com/ukama/ukama/systems/node/software/pb/gen"
	"github.com/ukama/ukama/systems/node/software/pb/gen/mocks"
)

const testNode = "uk-sa2450-tnode-v0-0001"

func TestSoftwareList(t *testing.T) {
	svc := &mocks.SoftwareServiceClient{}
	rows := []*pb.Software{{NodeId: testNode, Name: "meshd", DesiredVersion: "1.2.3"}}
	svc.On("GetSoftwareList", mock.Anything, &pb.GetSoftwareListRequest{
		NodeId:  testNode,
		Status:  upb.SoftwareStatus_update_available,
		AppName: "meshd",
	}).Return(&pb.GetSoftwareListResponse{Software: rows}, nil).Once()

	got, err := NewSoftwareFromClient(svc, time.Second).List(testNode,
		upb.SoftwareStatus_update_available, "meshd")

	require.NoError(t, err)
	assert.Equal(t, rows, got)
	svc.AssertExpectations(t)
}

func TestSoftwareList_Error(t *testing.T) {
	svc := &mocks.SoftwareServiceClient{}
	svc.On("GetSoftwareList", mock.Anything, mock.Anything).
		Return(nil, errors.New("unavailable")).Once()

	got, err := NewSoftwareFromClient(svc, time.Second).List("",
		upb.SoftwareStatus_unknown, "")

	assert.Nil(t, got)
	assert.Error(t, err)
}

func TestSoftwareUpdate(t *testing.T) {
	svc := &mocks.SoftwareServiceClient{}
	svc.On("UpdateSoftware", mock.Anything, &pb.UpdateSoftwareRequest{
		NodeId:       testNode,
		Name:         "meshd",
		Tag:          "1.2.3",
		OperationId:  "op-a",
		FencingToken: 7,
	}).Return(&pb.UpdateSoftwareResponse{}, nil).Once()
	svc.On("UpdateSoftware", mock.Anything, mock.Anything).
		Return(nil, errors.New("node update pending")).Once()
	software := NewSoftwareFromClient(svc, time.Second)

	assert.NoError(t, software.Update(testNode, "meshd", "1.2.3", "op-a", 7))
	assert.Error(t, software.Update(testNode, "gpsd", "1.0.0", "op-a", 7))
	svc.AssertExpectations(t)
}

func TestSoftwareClose(t *testing.T) {
	software := NewSoftware("localhost:9090", time.Second)
	software.Close()

	NewSoftwareFromClient(&mocks.SoftwareServiceClient{}, time.Second).Close()
}
