/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package server_test

import (
	"context"
	"errors"
	"testing"
	"time"

	"github.com/DATA-DOG/go-sqlmock"
	"github.com/stretchr/testify/mock"
	"github.com/tj/assert"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
	"gorm.io/gorm"

	"github.com/ukama/ukama/systems/common/rest/client"
	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/subscriber/sim-manager/mocks"
	"github.com/ukama/ukama/systems/subscriber/sim-manager/pkg/server"

	cmocks "github.com/ukama/ukama/systems/common/mocks"
	epb "github.com/ukama/ukama/systems/common/pb/gen/events"
	upb "github.com/ukama/ukama/systems/common/pb/gen/ukama"
	cdplan "github.com/ukama/ukama/systems/common/rest/client/dataplan"
	cnuc "github.com/ukama/ukama/systems/common/rest/client/nucleus"
	cpay "github.com/ukama/ukama/systems/common/rest/client/payments"
	creg "github.com/ukama/ukama/systems/common/rest/client/registry"
	subspb "github.com/ukama/ukama/systems/subscriber/registry/pb/gen"
	subsmocks "github.com/ukama/ukama/systems/subscriber/registry/pb/gen/mocks"
	pb "github.com/ukama/ukama/systems/subscriber/sim-manager/pb/gen"
	sims "github.com/ukama/ukama/systems/subscriber/sim-manager/pkg/db"
	splpb "github.com/ukama/ukama/systems/subscriber/sim-pool/pb/gen"
	splmocks "github.com/ukama/ukama/systems/subscriber/sim-pool/pb/gen/mocks"
)

const (
	testIccid       = "8910300123456789053"
	testImsi        = "001012223334445"
	simId           = "e044081b-fbbe-45e9-8f78-0f9c0f112977"
	OrgName         = "testorg"
	orgId           = "592f7a8e-f318-4d3a-aab8-8d4187cde7f9"
	simTypeOperator = "operator_data"
	simTypeTest     = "test"
	cdrType         = "data"
	from            = "2022-12-01T00:00:00Z"
	to              = "2023-12-01T00:00:00Z"
	bytesUsed       = 28901234567
	cost            = 100.99

	maxSimsPerSubscriber = uint32(1)
)

func TestSimManagerServer_ListPackagesForSim(t *testing.T) {
	resp := make([]sims.Package, 1)

	t.Run("SimPackagesFound", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()
		dataplanId := uuid.NewV4()

		pckgResp := sims.Package{
			Id:               packageId,
			SimId:            simId,
			IsCurrentlyInUse: true,
			IsExpired:        true,
			PackageId:        dataplanId,
		}

		resp[0] = pckgResp

		filterTrue := true
		packageRepo.On("List", simId.String(), dataplanId.String(), from, to,
			from, to, &filterTrue, &filterTrue, uint32(0), false).Return(resp, nil)

		s := server.NewSimManagerServer(OrgName, nil, packageRepo, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		list, err := s.ListPackagesForSim(context.TODO(), &pb.ListPackagesForSimRequest{
			SimId:            simId.String(),
			FromStartDate:    from,
			ToStartDate:      to,
			FromEndDate:      from,
			ToEndDate:        to,
			IsCurrentlyInUse: true,
			IsExpired:        true,
			DataPlanId:       dataplanId.String(),
			Count:            uint32(0),
			Sort:             false,
		})

		assert.NoError(t, err)
		assert.NotNil(t, list)
	})

	t.Run("SimIdNotValid", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		dataplanId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, nil, packageRepo, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		list, err := s.ListPackagesForSim(context.TODO(), &pb.ListPackagesForSimRequest{
			SimId:            "lol",
			FromStartDate:    from,
			ToStartDate:      to,
			FromEndDate:      from,
			ToEndDate:        to,
			IsCurrentlyInUse: true,
			IsExpired:        true,
			DataPlanId:       dataplanId.String(),
			Count:            uint32(0),
			Sort:             false,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

	t.Run("DataplanIdNotValid", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, nil, packageRepo, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		list, err := s.ListPackagesForSim(context.TODO(), &pb.ListPackagesForSimRequest{
			SimId:            simId.String(),
			FromStartDate:    from,
			ToStartDate:      to,
			FromEndDate:      from,
			ToEndDate:        to,
			IsCurrentlyInUse: true,
			IsExpired:        true,
			DataPlanId:       "lol",
			Count:            uint32(0),
			Sort:             false,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

	t.Run("FromStartDateNotValid", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		dataplanId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, nil, packageRepo, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		list, err := s.ListPackagesForSim(context.TODO(), &pb.ListPackagesForSimRequest{
			SimId:            simId.String(),
			FromStartDate:    "lol",
			ToStartDate:      to,
			FromEndDate:      from,
			ToEndDate:        to,
			IsCurrentlyInUse: true,
			IsExpired:        true,
			DataPlanId:       dataplanId.String(),
			Count:            uint32(0),
			Sort:             false,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

	t.Run("ToStartDateNotValid", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		dataplanId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, nil, packageRepo, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		list, err := s.ListPackagesForSim(context.TODO(), &pb.ListPackagesForSimRequest{
			SimId:            simId.String(),
			FromStartDate:    from,
			ToStartDate:      "lol",
			FromEndDate:      from,
			ToEndDate:        to,
			IsCurrentlyInUse: true,
			IsExpired:        true,
			DataPlanId:       dataplanId.String(),
			Count:            uint32(0),
			Sort:             false,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

	t.Run("FromEndDateNotValid", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		dataplanId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, nil, packageRepo, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		list, err := s.ListPackagesForSim(context.TODO(), &pb.ListPackagesForSimRequest{
			SimId:            simId.String(),
			FromStartDate:    from,
			ToStartDate:      to,
			FromEndDate:      "lol",
			ToEndDate:        to,
			IsCurrentlyInUse: true,
			IsExpired:        true,
			DataPlanId:       dataplanId.String(),
			Count:            uint32(0),
			Sort:             false,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

	t.Run("ToDateNotValid", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		dataplanId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, nil, packageRepo, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		list, err := s.ListPackagesForSim(context.TODO(), &pb.ListPackagesForSimRequest{
			SimId:            simId.String(),
			FromStartDate:    from,
			ToStartDate:      to,
			FromEndDate:      from,
			ToEndDate:        "lol",
			IsCurrentlyInUse: true,
			IsExpired:        true,
			DataPlanId:       dataplanId.String(),
			Count:            uint32(0),
			Sort:             false,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

	t.Run("ToEndDateNotValid", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		dataplanId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, nil, packageRepo, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		list, err := s.ListPackagesForSim(context.TODO(), &pb.ListPackagesForSimRequest{
			SimId:            simId.String(),
			FromStartDate:    from,
			ToStartDate:      to,
			FromEndDate:      "lol",
			ToEndDate:        to,
			IsCurrentlyInUse: true,
			IsExpired:        true,
			DataPlanId:       dataplanId.String(),
			Count:            uint32(0),
			Sort:             false,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

	t.Run("ListError", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		packageRepo.On("List", simId, "", "", "", "", "", (*bool)(nil), (*bool)(nil),
			uint32(0), false).Return(nil, errors.New("package list for sim error"))

		s := server.NewSimManagerServer(OrgName, nil, packageRepo, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		list, err := s.ListPackagesForSim(context.TODO(), &pb.ListPackagesForSimRequest{
			SimId: simId,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

}

func TestSimManagerServer_ListSims(t *testing.T) {
	resp := make([]sims.Sim, 1)

	t.Run("SimFound", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()
		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()

		simResp := sims.Sim{
			Id:           simId,
			SubscriberId: subscriberId,
			NetworkId:    networkId,
			Iccid:        testIccid,
			Status:       ukama.SimStatusServiceOff,
			Type:         ukama.SimTypeTest,
			IsPhysical:   true,
		}

		resp[0] = simResp

		simRepo.On("List", testIccid, testImsi, subscriberId.String(), networkId.String(),
			ukama.SimTypeTest, ukama.SimStatusServiceOff, uint32(0), true,
			uint32(0), false).Return(resp, nil)

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		list, err := s.ListSims(context.TODO(), &pb.ListSimsRequest{
			Iccid:         testIccid,
			Imsi:          testImsi,
			SubscriberId:  subscriberId.String(),
			NetworkId:     networkId.String(),
			SimType:       ukama.SimTypeTest.String(),
			SimStatus:     ukama.SimStatusServiceOff.String(),
			TrafficPolicy: uint32(0),
			IsPhysical:    true,
			Count:         uint32(0),
			Sort:          false,
		})

		assert.NoError(t, err)
		assert.NotNil(t, list)
		assertList(t, list, resp)
	})

	t.Run("SubscriberNotValid", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		networkId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		list, err := s.ListSims(context.TODO(), &pb.ListSimsRequest{
			Iccid:         testIccid,
			Imsi:          testImsi,
			SubscriberId:  "lol",
			NetworkId:     networkId.String(),
			SimType:       ukama.SimTypeTest.String(),
			SimStatus:     ukama.SimStatusServiceOff.String(),
			TrafficPolicy: uint32(0),
			IsPhysical:    true,
			Count:         uint32(0),
			Sort:          false,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

	t.Run("NetworkNotValid", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		subscriberId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		list, err := s.ListSims(context.TODO(), &pb.ListSimsRequest{
			Iccid:         testIccid,
			Imsi:          testImsi,
			SubscriberId:  subscriberId.String(),
			NetworkId:     "lol",
			SimType:       ukama.SimTypeTest.String(),
			SimStatus:     ukama.SimStatusServiceOff.String(),
			TrafficPolicy: uint32(0),
			IsPhysical:    true,
			Count:         uint32(0),
			Sort:          false,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

	t.Run("SimTypeNotValid", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		list, err := s.ListSims(context.TODO(), &pb.ListSimsRequest{
			Iccid:         testIccid,
			Imsi:          testImsi,
			SubscriberId:  subscriberId.String(),
			NetworkId:     networkId.String(),
			SimType:       "lol",
			SimStatus:     ukama.SimStatusServiceOff.String(),
			TrafficPolicy: uint32(0),
			IsPhysical:    true,
			Count:         uint32(0),
			Sort:          false,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

	t.Run("SimStatusNotValid", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		list, err := s.ListSims(context.TODO(), &pb.ListSimsRequest{
			Iccid:         testIccid,
			Imsi:          testImsi,
			SubscriberId:  subscriberId.String(),
			NetworkId:     networkId.String(),
			SimType:       ukama.SimTypeTest.String(),
			SimStatus:     "lol",
			TrafficPolicy: uint32(0),
			IsPhysical:    true,
			Count:         uint32(0),
			Sort:          false,
		})

		assert.Error(t, err)
		assert.Nil(t, list)
	})

	t.Run("ListError", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		simRepo.On("List", "", "", "", "", ukama.SimTypeUnknown, ukama.SimStatusUnknown, uint32(0), false,
			uint32(0), false).Return(nil, errors.New("sim list error"))

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		list, err := s.ListSims(context.TODO(), &pb.ListSimsRequest{})

		assert.Error(t, err)
		assert.Nil(t, list)
	})
}

func TestSimManagerServer_GetSim(t *testing.T) {
	t.Run("SimFound", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		sim := simRepo.On("Get", simId).
			Return(&sims.Sim{Id: simId,
				Iccid:      testIccid,
				Status:     ukama.SimStatusServiceOff,
				Type:       ukama.SimTypeTest,
				IsPhysical: false,
			}, nil).
			Once().
			ReturnArguments.Get(0).(*sims.Sim)

		agentAdapter := agentFactory.On("GetAgentAdapter", sim.Type).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("GetSim", mock.Anything,
			sim.Iccid).Return(nil, nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		simResp, err := s.GetSim(context.TODO(), &pb.SimRequest{
			SimId: simId.String()})

		assert.NoError(t, err)
		assert.NotNil(t, simResp)
		assert.Equal(t, simId.String(), simResp.GetSim().GetId())
		assert.Equal(t, false, simResp.GetSim().IsPhysical)
		simRepo.AssertExpectations(t)
	})

	t.Run("AgentFactoryFailure", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{Id: simId,
				Iccid:      testIccid,
				Status:     ukama.SimStatusServiceOff,
				Type:       ukama.SimTypeTest,
				IsPhysical: false,
			}, nil).
			Once()

		agentFactory.On("GetAgentAdapter", mock.Anything).
			Return(nil, false)

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		simResp, err := s.GetSim(context.TODO(), &pb.SimRequest{
			SimId: simId.String()})

		assert.Error(t, err)
		assert.Nil(t, simResp)
		simRepo.AssertExpectations(t)
	})

	t.Run("AgentAdapterFailure", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		sim := simRepo.On("Get", simId).
			Return(&sims.Sim{Id: simId,
				Iccid:      testIccid,
				Status:     ukama.SimStatusServiceOff,
				Type:       ukama.SimTypeTest,
				IsPhysical: false,
			}, nil).
			Once().
			ReturnArguments.Get(0).(*sims.Sim)

		agentAdapter := agentFactory.On("GetAgentAdapter", sim.Type).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("GetSim", mock.Anything,
			sim.Iccid).Return(nil, errors.New("fail to get sim details from remote agent")).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		simResp, err := s.GetSim(context.TODO(), &pb.SimRequest{
			SimId: simId.String()})

		assert.NoError(t, err)
		assert.NotNil(t, simResp)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimNotFound", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}

		simId := uuid.Nil

		simRepo.On("Get", simId).Return(nil, gorm.ErrRecordNotFound).Once()

		s := server.NewSimManagerServer(OrgName, simRepo,
			nil, nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		simResp, err := s.GetSim(context.TODO(), &pb.SimRequest{
			SimId: simId.String()})

		assert.Error(t, err)
		assert.Nil(t, simResp)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimUUIDInvalid", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}

		simId := "1"

		s := server.NewSimManagerServer(OrgName, simRepo,
			nil, nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		simResp, err := s.GetSim(context.TODO(), &pb.SimRequest{
			SimId: simId})

		assert.Error(t, err)
		assert.Nil(t, simResp)
		simRepo.AssertExpectations(t)
	})
}

func TestSimManagerServer_GetUsages(t *testing.T) {
	t.Run("SimFound", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		sim := simRepo.On("Get", simId).
			Return(&sims.Sim{Id: simId,
				Iccid:      testIccid,
				Status:     ukama.SimStatusServiceOff,
				Type:       ukama.SimTypeTest,
				IsPhysical: false,
			}, nil).
			Once().
			ReturnArguments.Get(0).(*sims.Sim)

		packageRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything).
			Return([]sims.Package{}, nil).Once()

		agentAdapter := agentFactory.On("GetAgentAdapter", sim.Type).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("GetUsages", mock.Anything,
			sim.Iccid, mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything).
			Return(map[string]any{}, map[string]any{}, nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		usagesResp, err := s.GetUsages(context.TODO(), &pb.UsageRequest{
			SimId: simId.String(),
			Type:  ukama.CdrTypeData.String(),
		})

		assert.NoError(t, err)
		assert.NotNil(t, usagesResp)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimNotFound", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}

		simId := uuid.Nil

		simRepo.On("Get", simId).Return(nil, gorm.ErrRecordNotFound).Once()

		s := server.NewSimManagerServer(OrgName, simRepo,
			nil, nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		usagesResp, err := s.GetUsages(context.TODO(), &pb.UsageRequest{
			SimId: simId.String(),
			Type:  ukama.CdrTypeData.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, usagesResp)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimUUIDInvalid", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}

		simId := "1"

		s := server.NewSimManagerServer(OrgName, simRepo,
			nil, nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		usagesResp, err := s.GetUsages(context.TODO(), &pb.UsageRequest{
			SimId: simId})

		assert.Error(t, err)
		assert.Nil(t, usagesResp)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimTypeSupported", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		sType := ukama.ParseSimType(simTypeOperator)

		agentAdapter := agentFactory.On("GetAgentAdapter", sType).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("GetUsages", mock.Anything,
			"", mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything).
			Return(map[string]any{}, map[string]any{}, nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		usagesResp, err := s.GetUsages(context.TODO(), &pb.UsageRequest{
			SimType: simTypeOperator,
			Type:    ukama.CdrTypeData.String(),
		})

		assert.NoError(t, err)
		assert.NotNil(t, usagesResp)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimTypeNotSupported", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		usagesResp, err := s.GetUsages(context.TODO(), &pb.UsageRequest{
			SimType: "lol",
		})

		assert.Error(t, err)
		assert.Nil(t, usagesResp)
		simRepo.AssertExpectations(t)
	})
}

func TestSimManagerServer_GetSimsBySubscriber(t *testing.T) {
	t.Run("SubscriberFound", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}

		simId := uuid.NewV4()
		subscriberId := uuid.NewV4()

		simRepo.On("GetBySubscriber", subscriberId).Return(
			[]sims.Sim{
				{Id: simId,
					SubscriberId: subscriberId,
					IsPhysical:   false,
				}}, nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo,
			nil, nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		simResp, err := s.GetSimsBySubscriber(context.TODO(),
			&pb.GetSimsBySubscriberRequest{SubscriberId: subscriberId.String()})

		assert.NoError(t, err)
		assert.NotNil(t, simResp)
		assert.Equal(t, simId.String(), simResp.GetSims()[0].GetId())
		assert.Equal(t, subscriberId.String(), simResp.SubscriberId)
		simRepo.AssertExpectations(t)
	})

	t.Run("UnexpectedError", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}

		subscriberId := uuid.Nil

		simRepo.On("GetBySubscriber", subscriberId).Return(
			nil, errors.New("some unexpected error has occurred")).Once()

		s := server.NewSimManagerServer(OrgName, simRepo,
			nil, nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		simResp, err := s.GetSimsBySubscriber(context.TODO(), &pb.GetSimsBySubscriberRequest{
			SubscriberId: subscriberId.String()})

		assert.Error(t, err)
		assert.Nil(t, simResp)
		simRepo.AssertExpectations(t)
	})

	t.Run("SubscriberUUIDInvalid", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}

		subscriberId := "1"

		s := server.NewSimManagerServer(OrgName, simRepo,
			nil, nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		simResp, err := s.GetSimsBySubscriber(context.TODO(), &pb.GetSimsBySubscriberRequest{
			SubscriberId: subscriberId})

		assert.Error(t, err)
		assert.Nil(t, simResp)
		simRepo.AssertExpectations(t)
	})
}

func TestSimManagerServer_GetSimsByNetwork(t *testing.T) {
	t.Run("NetworkFound", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}

		simId := uuid.NewV4()
		networkId := uuid.NewV4()

		simRepo.On("GetByNetwork", networkId).Return(
			[]sims.Sim{
				{Id: simId,
					NetworkId:  networkId,
					IsPhysical: false,
				}}, nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo,
			nil, nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		simResp, err := s.GetSimsByNetwork(context.TODO(),
			&pb.GetSimsByNetworkRequest{NetworkId: networkId.String()})

		assert.NoError(t, err)
		assert.NotNil(t, simResp)
		assert.Equal(t, simId.String(), simResp.GetSims()[0].GetId())
		assert.Equal(t, networkId.String(), simResp.NetworkId)
		simRepo.AssertExpectations(t)
	})

	t.Run("SomeUnexpectedErrorAsOccurred", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}

		networkId := uuid.Nil

		simRepo.On("GetByNetwork", networkId).Return(
			nil, errors.New("some unexpected error has occurred")).Once()

		s := server.NewSimManagerServer(OrgName, simRepo,
			nil, nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		simResp, err := s.GetSimsByNetwork(context.TODO(), &pb.GetSimsByNetworkRequest{
			NetworkId: networkId.String()})

		assert.Error(t, err)
		assert.Nil(t, simResp)
		simRepo.AssertExpectations(t)
	})

	t.Run("NetworkUUIDInvalid", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}

		networkId := "1"

		s := server.NewSimManagerServer(OrgName, simRepo,
			nil, nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		simResp, err := s.GetSimsByNetwork(context.TODO(), &pb.GetSimsByNetworkRequest{
			NetworkId: networkId})

		assert.Error(t, err)
		assert.Nil(t, simResp)
		simRepo.AssertExpectations(t)
	})
}

func TestSimManagerServer_GetPackagesForSim(t *testing.T) {
	t.Run("SimFound", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		packageRepo.On("GetBySim", simId).Return(
			[]sims.Package{
				{Id: packageId,
					SimId:            simId,
					IsCurrentlyInUse: false,
				}}, nil).Once()

		s := server.NewSimManagerServer(OrgName, nil, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.GetPackagesForSim(context.TODO(),
			&pb.GetPackagesForSimRequest{SimId: simId.String()})

		assert.NoError(t, err)
		assert.NotNil(t, resp)
		assert.Equal(t, packageId.String(), resp.GetPackages()[0].GetId())
		assert.Equal(t, simId.String(), resp.SimId)
		packageRepo.AssertExpectations(t)
	})

	t.Run("SomeUnexpectedErrorAsOccurred", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}

		simId := uuid.Nil

		packageRepo.On("GetBySim", simId).Return(
			nil, errors.New("some unexpected error has occurred")).Once()

		s := server.NewSimManagerServer(OrgName, nil, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.GetPackagesForSim(context.TODO(), &pb.GetPackagesForSimRequest{
			SimId: simId.String()})

		assert.Error(t, err)
		assert.Nil(t, resp)
		packageRepo.AssertExpectations(t)
	})

	t.Run("SimUUIDInvalid", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}

		simId := "1"

		s := server.NewSimManagerServer(OrgName, nil, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.GetPackagesForSim(context.TODO(), &pb.GetPackagesForSimRequest{
			SimId: simId})

		assert.Error(t, err)
		assert.Nil(t, resp)
		packageRepo.AssertExpectations(t)
	})
}

func TestSimManagerServer_AllocateSim(t *testing.T) {
	t.Run("SimAndPackageFound", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		msgbusClient := &cmocks.MsgBusServiceClient{}
		simPoolService := &mocks.SimPoolClientProvider{}
		subscriberService := &mocks.SubscriberRegistryClientProvider{}
		packageClient := &cmocks.PackageClient{}
		netClient := &cmocks.NetworkClient{}
		orgClient := &cmocks.OrgClient{}
		userClient := &cmocks.UserClient{}
		paymentClient := &cmocks.PaymentClient{}
		agentFactory := &mocks.AgentFactory{}
		tokCodec := &mocks.Codec{}

		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()
		packageId := uuid.NewV4()
		simPackageIDString := "00000000-0000-0000-0000-000000000000"
		orgId := uuid.NewV4()

		subscriberClient := subscriberService.On("GetClient").
			Return(&subsmocks.RegistryServiceClient{}, nil).
			Once().
			ReturnArguments.Get(0).(*subsmocks.RegistryServiceClient)

		subscriberClient.On("Get", mock.Anything,
			&subspb.GetSubscriberRequest{SubscriberId: subscriberId.String()}).
			Return(&subspb.GetSubscriberResponse{
				Subscriber: &upb.Subscriber{
					SubscriberId: subscriberId.String(),
					NetworkId:    networkId.String(),
					Email:        "test@example.com",
					Name:         "Test User",
				},
			}, nil).Once()

		packageInfo := &cdplan.PackageInfo{
			IsActive:   true,
			Duration:   3600,
			SimType:    simTypeTest,
			DataVolume: 10,
			DataUnit:   "GB",
			Name:       "Test Package",
			Amount:     100,
		}

		packageClient.On("Get", packageId.String()).
			Return(packageInfo, nil).
			Times(1)

		netClient.On("Get", networkId.String()).
			Return(&creg.NetworkInfo{
				IsDeactivated: false,
				TrafficPolicy: 0,
				Name:          "Test Network",
			}, nil).Once()

		simPoolClient := simPoolService.On("GetClient").
			Return(&splmocks.SimServiceClient{}, nil).
			Once().
			ReturnArguments.Get(0).(*splmocks.SimServiceClient)

		simPoolResp := simPoolClient.On("Get", mock.Anything,
			&splpb.GetRequest{IsPhysicalSim: false,
				SimType: simTypeTest,
			}).
			Return(&splpb.GetResponse{
				Sim: &splpb.Sim{
					Iccid:      testIccid,
					IsPhysical: false,
					SimType:    simTypeTest,
					QrCode:     "test-qr-code",
				},
			}, nil).Once().
			ReturnArguments.Get(0).(*splpb.GetResponse)

		sim := &sims.Sim{
			SubscriberId: subscriberId,
			NetworkId:    networkId,
			Iccid:        testIccid,
			Type:         ukama.SimTypeTest,
			Status:       ukama.SimStatusServiceOff,
			IsPhysical:   simPoolResp.Sim.IsPhysical,
			SyncStatus:   ukama.StatusTypePending,
			Package: sims.Package{
				PackageId:        packageId,
				InitialData:      10737418240,
				IsCurrentlyInUse: true,
				DefaultDuration:  3600,
			},
		}

		agentAdapter := agentFactory.On("GetAgentAdapter", sim.Type).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("BindSim", mock.Anything,
			client.AgentRequestData{
				Iccid:        testIccid,
				Imsi:         sim.Imsi,
				SimPackageId: simPackageIDString,
				PackageId:    packageId.String(),
				NetworkId:    sim.NetworkId.String(),
			}).Return(nil, nil).Once()

		simRepo.On("AddWithSubscriberLimit", sim, maxSimsPerSubscriber, mock.Anything).
			Run(func(args mock.Arguments) {
				prepare, ok := args.Get(2).(func(*sims.Sim, *gorm.DB) error)
				assert.True(t, ok)
				assert.NoError(t, prepare(args.Get(0).(*sims.Sim), nil))
			}).
			Return(nil).Once()

		// The sale is recorded as a provisioned cash payment (package already
		// added above), so the payment.success handler will skip re-adding it.
		paymentClient.On("Add", mock.MatchedBy(func(req cpay.AddPaymentRequest) bool {
			return req.ItemId == packageId.String() &&
				req.PaymentMethod == "cash" &&
				req.ItemType == "package" &&
				req.Metadata["sim"] != "" &&
				req.Metadata["provisioned"] == "true"
		})).Return(&cpay.PaymentInfo{Id: uuid.NewV4().String(), Status: "completed"}, nil).Once()

		orgClient.On("Get", OrgName).
			Return(&cnuc.OrgInfo{
				Name:  OrgName,
				Owner: orgId.String(),
			}, nil).Once()

		userClient.On("GetById", orgId.String()).
			Return(&cnuc.UserInfo{
				Name: "test-user",
			}, nil).Once()

		var publishedEvt *epb.EventSimAllocation
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once().
			Run(func(args mock.Arguments) {
				publishedEvt, _ = args.Get(1).(*epb.EventSimAllocation)
			})

		simRepo.On("List", "", "", subscriberId.String(), "", ukama.SimTypeUnknown,
			ukama.SimStatusUnknown, uint32(0), false, uint32(0), false).
			Return([]sims.Sim{}, nil).Once()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything).Return([]sims.Sim{}, nil).Twice()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo, agentFactory,
			packageClient, subscriberService, simPoolService, tokCodec, msgbusClient, orgId.String(), "",
			netClient, orgClient, userClient, paymentClient, maxSimsPerSubscriber)

		resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
			SubscriberId: subscriberId.String(), NetworkId: networkId.String(),
			PackageId: packageId.String(), SimType: simTypeTest, SimToken: "",
		})

		assert.NoError(t, err)
		assert.NotNil(t, resp)

		assert.NotNil(t, publishedEvt)
		assert.Equal(t, "test@example.com", publishedEvt.SubscriberEmail)
		assert.Equal(t, OrgName, publishedEvt.OrgName)
		assert.Equal(t, "test-user", publishedEvt.OwnerName)
		assert.Equal(t, packageId.String(), publishedEvt.DataPlanId)
		assert.Equal(t, resp.Sim.Id, publishedEvt.Id)
		assert.Equal(t, resp.Sim.Package.Id, publishedEvt.PackageId)
		assert.NotEqual(t, uuid.Nil.String(), publishedEvt.Id)
		assert.NotEqual(t, uuid.Nil.String(), publishedEvt.PackageId)
		assert.Equal(t, 3600*time.Minute, publishedEvt.PackageEndDate.AsTime().
			Sub(publishedEvt.PackageStartDate.AsTime()))

		simRepo.AssertExpectations(t)
		subscriberService.AssertExpectations(t)
		subscriberClient.AssertExpectations(t)
		simPoolService.AssertExpectations(t)
		simPoolClient.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		packageClient.AssertExpectations(t)
		paymentClient.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
		orgClient.AssertExpectations(t)
		userClient.AssertExpectations(t)
	})

	t.Run("SimTokenNotValid", func(t *testing.T) {
		simPoolService := &mocks.SimPoolClientProvider{}
		subscriberService := &mocks.SubscriberRegistryClientProvider{}
		packageClient := &cmocks.PackageClient{}
		tokCodec := &mocks.Codec{}
		simRepo := &mocks.SimRepo{}

		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()
		packageId := uuid.NewV4()
		orgId := uuid.NewV4()

		simRepo.On("List", "", "", subscriberId.String(), "", ukama.SimTypeUnknown,
			ukama.SimStatusUnknown, uint32(0), false, uint32(0), false).
			Return([]sims.Sim{}, nil).Once()

		subscriberClient := subscriberService.On("GetClient").
			Return(&subsmocks.RegistryServiceClient{}, nil).
			Once().
			ReturnArguments.Get(0).(*subsmocks.RegistryServiceClient)

		subscriberClient.On("Get", mock.Anything,
			&subspb.GetSubscriberRequest{SubscriberId: subscriberId.String()}).
			Return(&subspb.GetSubscriberResponse{
				Subscriber: &upb.Subscriber{
					SubscriberId: subscriberId.String(),
					NetworkId:    networkId.String(),
					Email:        "test@example.com",
					Name:         "Test User",
				},
			}, nil).Once()

		packageInfo := &cdplan.PackageInfo{
			IsActive:   true,
			Duration:   3600,
			SimType:    simTypeTest,
			DataVolume: 10,
			DataUnit:   "GB",
			Name:       "Test Package",
			Amount:     100,
		}

		packageClient.On("Get", packageId.String()).
			Return(packageInfo, nil).
			Times(1)

		simPoolClient := simPoolService.On("GetClient").
			Return(&splmocks.SimServiceClient{}, nil).
			Once().
			ReturnArguments.Get(0).(*splmocks.SimServiceClient)

		tokCodec.On("GetIccidFromToken", "lol").
			Return("", errors.New("failed to decode sim token")).
			Times(1)

		s := server.NewSimManagerServer(OrgName, simRepo, nil, nil,
			packageClient, subscriberService, simPoolService, tokCodec, nil, orgId.String(), "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
			SubscriberId: subscriberId.String(), NetworkId: networkId.String(),
			PackageId: packageId.String(), SimType: simTypeTest, SimToken: "lol",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		simRepo.AssertExpectations(t)
		subscriberService.AssertExpectations(t)
		subscriberClient.AssertExpectations(t)
		simPoolService.AssertExpectations(t)
		simPoolClient.AssertExpectations(t)
		packageClient.AssertExpectations(t)
	})

	t.Run("SimpoolServiceClientNotFound", func(t *testing.T) {
		simPoolService := &mocks.SimPoolClientProvider{}
		subscriberService := &mocks.SubscriberRegistryClientProvider{}
		packageClient := &cmocks.PackageClient{}
		tokCodec := &mocks.Codec{}
		simRepo := &mocks.SimRepo{}

		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()
		packageId := uuid.NewV4()
		orgId := uuid.NewV4()

		simRepo.On("List", "", "", subscriberId.String(), "", ukama.SimTypeUnknown,
			ukama.SimStatusUnknown, uint32(0), false, uint32(0), false).
			Return([]sims.Sim{}, nil).Once()

		subscriberClient := subscriberService.On("GetClient").
			Return(&subsmocks.RegistryServiceClient{}, nil).
			Once().
			ReturnArguments.Get(0).(*subsmocks.RegistryServiceClient)

		subscriberClient.On("Get", mock.Anything,
			&subspb.GetSubscriberRequest{SubscriberId: subscriberId.String()}).
			Return(&subspb.GetSubscriberResponse{
				Subscriber: &upb.Subscriber{
					SubscriberId: subscriberId.String(),
					NetworkId:    networkId.String(),
					Email:        "test@example.com",
					Name:         "Test User",
				},
			}, nil).Once()

		packageInfo := &cdplan.PackageInfo{
			IsActive:   true,
			Duration:   3600,
			SimType:    simTypeTest,
			DataVolume: 10,
			DataUnit:   "GB",
			Name:       "Test Package",
			Amount:     100,
		}

		packageClient.On("Get", packageId.String()).
			Return(packageInfo, nil).
			Times(1)

		simPoolService.On("GetClient").
			Return(nil, errors.New("failed to get sim pool service client"))

		s := server.NewSimManagerServer(OrgName, simRepo, nil, nil,
			packageClient, subscriberService, simPoolService, tokCodec, nil, orgId.String(), "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
			SubscriberId: subscriberId.String(), NetworkId: networkId.String(),
			PackageId: packageId.String(), SimType: simTypeTest, SimToken: "",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		simRepo.AssertExpectations(t)
		subscriberService.AssertExpectations(t)
		subscriberClient.AssertExpectations(t)
		simPoolService.AssertExpectations(t)
		packageClient.AssertExpectations(t)
	})

	t.Run("SubscriberNotRegisteredOnProvidedNetwork", func(t *testing.T) {
		subscriberService := &mocks.SubscriberRegistryClientProvider{}
		tokCodec := &mocks.Codec{}

		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()
		packageId := uuid.NewV4()

		subscriberClient := subscriberService.On("GetClient").
			Return(&subsmocks.RegistryServiceClient{}, nil).
			Once().
			ReturnArguments.Get(0).(*subsmocks.RegistryServiceClient)

		subscriberClient.On("Get", mock.Anything,
			&subspb.GetSubscriberRequest{SubscriberId: subscriberId.String()}).
			Return(&subspb.GetSubscriberResponse{
				Subscriber: &upb.Subscriber{
					SubscriberId: subscriberId.String(),
					NetworkId:    uuid.NewV4().String(),
				},
			}, nil).Once()

		s := server.NewSimManagerServer(OrgName, nil, nil, nil, nil, subscriberService,
			nil, tokCodec, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
			SubscriberId: subscriberId.String(),
			NetworkId:    networkId.String(),
			PackageId:    packageId.String(),
			SimType:      simTypeTest,
			SimToken:     "",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		subscriberService.AssertExpectations(t)
		subscriberClient.AssertExpectations(t)
	})

	t.Run("OrgPackageNoMoreActive", func(t *testing.T) {
		subscriberService := &mocks.SubscriberRegistryClientProvider{}
		packageClient := &cmocks.PackageClient{}
		tokCodec := &mocks.Codec{}

		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()
		packageId := uuid.NewV4()
		orgId := uuid.NewV4()

		subscriberClient := subscriberService.On("GetClient").
			Return(&subsmocks.RegistryServiceClient{}, nil).
			Once().
			ReturnArguments.Get(0).(*subsmocks.RegistryServiceClient)

		subscriberClient.On("Get", mock.Anything,
			&subspb.GetSubscriberRequest{SubscriberId: subscriberId.String()}).
			Return(&subspb.GetSubscriberResponse{
				Subscriber: &upb.Subscriber{
					SubscriberId: subscriberId.String(),
					NetworkId:    networkId.String(),
				},
			}, nil).Once()

		packageClient.On("Get", packageId.String()).
			Return(&cdplan.PackageInfo{
				OrgId:    orgId.String(),
				IsActive: false,
				Duration: 3600,
				SimType:  simTypeTest,
			}, nil).Once()

		s := server.NewSimManagerServer(OrgName, nil, nil, nil,
			packageClient, subscriberService, nil, tokCodec, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
			SubscriberId: subscriberId.String(),
			NetworkId:    networkId.String(),
			PackageId:    packageId.String(),
			SimType:      simTypeTest,
			SimToken:     "",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		subscriberService.AssertExpectations(t)
		subscriberClient.AssertExpectations(t)

		packageClient.AssertExpectations(t)
	})

	t.Run("PackageNotFound", func(t *testing.T) {
		subscriberService := &mocks.SubscriberRegistryClientProvider{}
		packageClient := &cmocks.PackageClient{}
		tokCodec := &mocks.Codec{}

		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()
		packageId := uuid.NewV4()

		subscriberClient := subscriberService.On("GetClient").
			Return(&subsmocks.RegistryServiceClient{}, nil).
			Once().
			ReturnArguments.Get(0).(*subsmocks.RegistryServiceClient)

		subscriberClient.On("Get", mock.Anything,
			&subspb.GetSubscriberRequest{SubscriberId: subscriberId.String()}).
			Return(&subspb.GetSubscriberResponse{
				Subscriber: &upb.Subscriber{
					SubscriberId: subscriberId.String(),
					NetworkId:    networkId.String(),
				},
			}, nil).Once()

		packageClient.On("Get", packageId.String()).
			Return(nil, errors.New("package not found")).Once()

		s := server.NewSimManagerServer(OrgName, nil, nil, nil,
			packageClient, subscriberService, nil, tokCodec, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
			SubscriberId: subscriberId.String(),
			NetworkId:    networkId.String(),
			PackageId:    packageId.String(),
			SimType:      simTypeTest,
			SimToken:     "",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		subscriberService.AssertExpectations(t)
		subscriberClient.AssertExpectations(t)

		packageClient.AssertExpectations(t)
	})

	t.Run("PackageIdNotValid", func(t *testing.T) {
		subscriberService := &mocks.SubscriberRegistryClientProvider{}
		tokCodec := &mocks.Codec{}

		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()

		subscriberClient := subscriberService.On("GetClient").
			Return(&subsmocks.RegistryServiceClient{}, nil).
			Once().
			ReturnArguments.Get(0).(*subsmocks.RegistryServiceClient)

		subscriberClient.On("Get", mock.Anything,
			&subspb.GetSubscriberRequest{SubscriberId: subscriberId.String()}).
			Return(&subspb.GetSubscriberResponse{
				Subscriber: &upb.Subscriber{
					SubscriberId: subscriberId.String(),
					NetworkId:    networkId.String(),
				},
			}, nil).Once()

		s := server.NewSimManagerServer(OrgName, nil, nil, nil,
			nil, subscriberService, nil, tokCodec, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
			SubscriberId: subscriberId.String(),
			NetworkId:    networkId.String(),
			PackageId:    "lol",
			SimType:      simTypeTest,
			SimToken:     "",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		subscriberService.AssertExpectations(t)
		subscriberClient.AssertExpectations(t)
	})

	t.Run("SubscriberInfoNotFound", func(t *testing.T) {
		subscriberService := &mocks.SubscriberRegistryClientProvider{}
		tokCodec := &mocks.Codec{}

		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()
		packageId := uuid.NewV4()

		subscriberClient := subscriberService.On("GetClient").
			Return(&subsmocks.RegistryServiceClient{}, nil).
			Once().
			ReturnArguments.Get(0).(*subsmocks.RegistryServiceClient)

		subscriberClient.On("Get", mock.Anything,
			&subspb.GetSubscriberRequest{SubscriberId: subscriberId.String()}).
			Return(nil, errors.New("subscriber record not found")).Once()

		s := server.NewSimManagerServer(OrgName, nil, nil, nil,
			nil, subscriberService, nil, tokCodec, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
			SubscriberId: subscriberId.String(),
			NetworkId:    networkId.String(),
			PackageId:    packageId.String(),
			SimType:      simTypeTest,
			SimToken:     "",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		subscriberService.AssertExpectations(t)
	})

	t.Run("SubscriberServiceClientNotFound", func(t *testing.T) {
		subscriberService := &mocks.SubscriberRegistryClientProvider{}
		tokCodec := &mocks.Codec{}

		subscriberId := uuid.NewV4()
		networkId := uuid.NewV4()
		packageId := uuid.NewV4()

		subscriberService.On("GetClient").
			Return(nil, errors.New("failed to get subscriber service client"))

		s := server.NewSimManagerServer(OrgName, nil, nil, nil,
			nil, subscriberService, nil, tokCodec, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
			SubscriberId: subscriberId.String(),
			NetworkId:    networkId.String(),
			PackageId:    packageId.String(),
			SimType:      simTypeTest,
			SimToken:     "",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		subscriberService.AssertExpectations(t)
	})

	t.Run("InvalidSubscriberId", func(t *testing.T) {
		networkId := uuid.NewV4()
		packageId := uuid.NewV4()
		tokCodec := &mocks.Codec{}

		s := server.NewSimManagerServer(OrgName, nil, nil, nil,
			nil, nil, nil, tokCodec, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
			SubscriberId: "lol",
			NetworkId:    networkId.String(),
			PackageId:    packageId.String(),
			SimType:      simTypeTest,
			SimToken:     "",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)
	})
}

func newAllocationDeps(subscriberId, networkId uuid.UUID) (
	*mocks.SubscriberRegistryClientProvider, *mocks.SimPoolClientProvider,
	*cmocks.NetworkClient) {
	subscriberClient := &subsmocks.RegistryServiceClient{}
	subscriberClient.On("Get", mock.Anything, mock.Anything).
		Return(&subspb.GetSubscriberResponse{
			Subscriber: &upb.Subscriber{
				SubscriberId: subscriberId.String(),
				NetworkId:    networkId.String(),
			},
		}, nil)

	subscriberService := &mocks.SubscriberRegistryClientProvider{}
	subscriberService.On("GetClient").Return(subscriberClient, nil)

	simPoolClient := &splmocks.SimServiceClient{}
	simPoolClient.On("Get", mock.Anything, mock.Anything).
		Return(&splpb.GetResponse{
			Sim: &splpb.Sim{Iccid: testIccid, SimType: simTypeTest},
		}, nil)

	simPoolService := &mocks.SimPoolClientProvider{}
	simPoolService.On("GetClient").Return(simPoolClient, nil)

	netClient := &cmocks.NetworkClient{}
	netClient.On("Get", networkId.String()).Return(&creg.NetworkInfo{}, nil)

	return subscriberService, simPoolService, netClient
}

func TestSimManagerServer_InvalidPlanSavesNothing(t *testing.T) {
	tests := []struct {
		name   string
		modify func(plan *cdplan.PackageInfo)
	}{
		{"ZeroDuration", func(plan *cdplan.PackageInfo) { plan.Duration = 0 }},
		{"ZeroDataVolume", func(plan *cdplan.PackageInfo) { plan.DataVolume = 0 }},
		{"SimTypeMismatch", func(plan *cdplan.PackageInfo) {
			plan.SimType = simTypeOperator
		}},
		{"UnknownDataUnit", func(plan *cdplan.PackageInfo) { plan.DataUnit = "lol" }},
	}

	for _, tt := range tests {
		subscriberId, networkId := uuid.NewV4(), uuid.NewV4()
		simId, packageId := uuid.NewV4(), uuid.NewV4()

		plan := &cdplan.PackageInfo{
			IsActive:   true,
			Duration:   3600,
			SimType:    simTypeTest,
			DataVolume: 10,
			DataUnit:   "GB",
		}
		tt.modify(plan)

		packageClient := &cmocks.PackageClient{}
		packageClient.On("Get", packageId.String()).Return(plan, nil)

		t.Run("AllocateSim"+tt.name, func(t *testing.T) {
			simRepo := &mocks.SimRepo{}
			simRepo.On("AddWithSubscriberLimit", mock.Anything, mock.Anything,
				mock.Anything).Return(nil)

			packageRepo := &mocks.PackageRepo{}
			msgbusClient := &cmocks.MsgBusServiceClient{}
			subscriberService, simPoolService, netClient := newAllocationDeps(
				subscriberId, networkId)

			s := server.NewSimManagerServer(OrgName, simRepo, packageRepo, nil,
				packageClient, subscriberService, simPoolService, nil, msgbusClient,
				orgId, "", netClient, nil, nil, nil, maxSimsPerSubscriber)

			resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
				SubscriberId: subscriberId.String(),
				NetworkId:    networkId.String(),
				PackageId:    packageId.String(),
				SimType:      simTypeTest,
			})

			simRepo.AssertNotCalled(t, "AddWithSubscriberLimit", mock.Anything,
				mock.Anything, mock.Anything)
			packageRepo.AssertNotCalled(t, "Add", mock.Anything, mock.Anything)
			msgbusClient.AssertNotCalled(t, "PublishRequest", mock.Anything,
				mock.Anything)
			assert.Nil(t, resp)
			assert.Equal(t, codes.InvalidArgument, status.Code(err))
		})

		t.Run("AddPackageForSim"+tt.name, func(t *testing.T) {
			simRepo := &mocks.SimRepo{}
			simRepo.On("Get", simId).
				Return(&sims.Sim{Id: simId, Type: ukama.SimTypeTest}, nil)

			packageRepo := &mocks.PackageRepo{}
			msgbusClient := &cmocks.MsgBusServiceClient{}

			s := server.NewSimManagerServer(OrgName, simRepo, packageRepo, nil,
				packageClient, nil, nil, nil, msgbusClient, orgId, "", nil, nil, nil, nil,
				maxSimsPerSubscriber)

			resp, err := s.AddPackageForSim(context.TODO(), &pb.AddPackageRequest{
				SimId:     simId.String(),
				PackageId: packageId.String(),
				StartDate: from,
			})

			packageRepo.AssertNotCalled(t, "Add", mock.Anything, mock.Anything)
			msgbusClient.AssertNotCalled(t, "PublishRequest", mock.Anything,
				mock.Anything)
			assert.Nil(t, resp)
			assert.Equal(t, codes.InvalidArgument, status.Code(err))
		})
	}
}

func TestSimManagerServer_AllocateSim_SubscriberSimLimit(t *testing.T) {
	tests := []struct {
		name        string
		allowed     uint32
		existing    []sims.Sim
		listErr     error
		reachesPool bool
		wantCode    codes.Code
	}{
		{
			name:     "ServiceOnSimReachesLimit",
			allowed:  1,
			existing: []sims.Sim{{Status: ukama.SimStatusServiceOn}},
			wantCode: codes.FailedPrecondition,
		},
		{
			name:     "ServiceOffSimReachesLimit",
			allowed:  1,
			existing: []sims.Sim{{Status: ukama.SimStatusServiceOff}},
			wantCode: codes.FailedPrecondition,
		},
		{
			name:        "TerminatedSimNotCounted",
			allowed:     1,
			existing:    []sims.Sim{{Status: ukama.SimStatusTerminated}},
			reachesPool: true,
			wantCode:    codes.Unknown,
		},
		{
			name:        "BelowHigherLimit",
			allowed:     2,
			existing:    []sims.Sim{{Status: ukama.SimStatusServiceOn}},
			reachesPool: true,
			wantCode:    codes.Unknown,
		},
		{
			name:    "HigherLimitReached",
			allowed: 2,
			existing: []sims.Sim{
				{Status: ukama.SimStatusServiceOn},
				{Status: ukama.SimStatusServiceOff},
				{Status: ukama.SimStatusTerminated},
			},
			wantCode: codes.FailedPrecondition,
		},
		{
			name:     "SimLookupFailure",
			allowed:  1,
			listErr:  errors.New("db unavailable"),
			wantCode: codes.Internal,
		},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			simRepo := &mocks.SimRepo{}
			simPoolService := &mocks.SimPoolClientProvider{}
			subscriberService := &mocks.SubscriberRegistryClientProvider{}
			packageClient := &cmocks.PackageClient{}

			subscriberId := uuid.NewV4()
			networkId := uuid.NewV4()
			packageId := uuid.NewV4()

			subscriberClient := subscriberService.On("GetClient").
				Return(&subsmocks.RegistryServiceClient{}, nil).
				Once().
				ReturnArguments.Get(0).(*subsmocks.RegistryServiceClient)

			subscriberClient.On("Get", mock.Anything,
				&subspb.GetSubscriberRequest{SubscriberId: subscriberId.String()}).
				Return(&subspb.GetSubscriberResponse{
					Subscriber: &upb.Subscriber{
						SubscriberId: subscriberId.String(),
						NetworkId:    networkId.String(),
					},
				}, nil).Once()

			packageClient.On("Get", packageId.String()).
				Return(&cdplan.PackageInfo{
					IsActive:   true,
					Duration:   3600,
					SimType:    simTypeTest,
					DataVolume: 10,
					DataUnit:   "GB",
				}, nil).Once()

			simRepo.On("List", "", "", subscriberId.String(), "", ukama.SimTypeUnknown,
				ukama.SimStatusUnknown, uint32(0), false, uint32(0), false).
				Return(tt.existing, tt.listErr).Once()

			if tt.reachesPool {
				simPoolService.On("GetClient").
					Return(nil, errors.New("sim pool unavailable")).Once()
			}

			s := server.NewSimManagerServer(OrgName, simRepo, nil, nil,
				packageClient, subscriberService, simPoolService, nil, nil, "", "", nil, nil, nil, nil,
				tt.allowed)

			resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
				SubscriberId: subscriberId.String(), NetworkId: networkId.String(),
				PackageId: packageId.String(), SimType: simTypeTest, SimToken: "",
			})

			assert.Error(t, err)
			assert.Nil(t, resp)
			assert.Equal(t, tt.wantCode, status.Code(err))

			simRepo.AssertExpectations(t)
			simRepo.AssertNotCalled(t, "AddWithSubscriberLimit", mock.Anything,
				mock.Anything, mock.Anything)
			simPoolService.AssertExpectations(t)
			subscriberService.AssertExpectations(t)
			subscriberClient.AssertExpectations(t)
			packageClient.AssertExpectations(t)
		})
	}
}

func TestSimManagerServer_AllocateSimSaveError(t *testing.T) {
	tests := []struct {
		name     string
		saveErr  error
		wantCode codes.Code
	}{
		{"InsertFailure", errors.New("package insert failure"), codes.Internal},
		{"LostConcurrentAllocation", sims.ErrSubscriberSimLimitReached,
			codes.FailedPrecondition},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			subscriberId, networkId := uuid.NewV4(), uuid.NewV4()
			packageId := uuid.NewV4()

			packageClient := &cmocks.PackageClient{}
			packageClient.On("Get", packageId.String()).Return(&cdplan.PackageInfo{
				IsActive:   true,
				Duration:   3600,
				SimType:    simTypeTest,
				DataVolume: 10,
				DataUnit:   "GB",
			}, nil)

			simRepo := &mocks.SimRepo{}
			simRepo.On("List", "", "", subscriberId.String(), "", ukama.SimTypeUnknown,
				ukama.SimStatusUnknown, uint32(0), false, uint32(0), false).
				Return([]sims.Sim{}, nil).Once()
			simRepo.On("AddWithSubscriberLimit", mock.Anything, maxSimsPerSubscriber,
				mock.Anything).Return(tt.saveErr).Once()

			msgbusClient := &cmocks.MsgBusServiceClient{}
			paymentClient := &cmocks.PaymentClient{}
			subscriberService, simPoolService, netClient := newAllocationDeps(
				subscriberId, networkId)

			s := server.NewSimManagerServer(OrgName, simRepo, nil, nil, packageClient,
				subscriberService, simPoolService, nil, msgbusClient, orgId, "",
				netClient, nil, nil, paymentClient, maxSimsPerSubscriber)

			resp, err := s.AllocateSim(context.TODO(), &pb.AllocateSimRequest{
				SubscriberId: subscriberId.String(),
				NetworkId:    networkId.String(),
				PackageId:    packageId.String(),
				SimType:      simTypeTest,
			})

			assert.Nil(t, resp)
			assert.Equal(t, tt.wantCode, status.Code(err))
			simRepo.AssertExpectations(t)
			paymentClient.AssertNotCalled(t, "Add", mock.Anything)
			msgbusClient.AssertNotCalled(t, "PublishRequest", mock.Anything,
				mock.Anything)
		})
	}
}

func TestSimManagerServer_SetPackageInUseForSim(t *testing.T) {
	t.Run("SimAndPackageFound", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		packageRepo := &mocks.PackageRepo{}
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		packageId := uuid.NewV4()
		dataPlanId := uuid.NewV4()
		simId := uuid.NewV4()

		simd := &sims.Sim{Id: simId,
			IsPhysical: false,
			Status:     ukama.SimStatusServiceOn,
			Type:       ukama.SimTypeTest,
		}

		simRepo.On("Get", simId).
			Return(simd, nil).
			Once()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{Id: packageId,
				SimId:            simId,
				PackageId:        dataPlanId,
				DefaultDuration:  1,
				EndDate:          time.Now().UTC().AddDate(0, 1, 0), // next month
				IsCurrentlyInUse: false,
				InitialData:      1024000000,
				Dlbr:             15000,
				Ulbr:             2000,
			}, nil).Once()

		packageRepo.On("Update",
			[]uuid.UUID{packageId},
			mock.MatchedBy(func(p *sims.Package) bool {
				return p.IsCurrentlyInUse && !p.StartDate.IsZero() && !p.EndDate.IsZero() && p.EndDate.After(p.StartDate)
			}),
			mock.Anything).Return(nil).Once()

		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		agentAdapter := agentFactory.On("GetAgentAdapter", simd.Type).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("UpdatePackage", mock.Anything,
			mock.MatchedBy(func(a client.AgentRequestData) bool {
				return a.Iccid == simd.Iccid &&
					a.PackageId == dataPlanId.String() &&
					a.SimPackageId == packageId.String() &&
					a.TotalData == 1024000000 &&
					a.Dlbr == 15000 &&
					a.Ulbr == 2000 &&
					a.StartTime > 0 &&
					a.EndTime > a.StartTime
			})).Return(nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			agentFactory, nil, nil, nil, nil, msgbusClient, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.SetPackageInUseForSim(context.TODO(), &pb.PackageRequest{
			SimId:     simId.String(),
			PackageId: packageId.String(),
		})

		assert.NoError(t, err)
		assert.NotNil(t, resp)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
		agentAdapter.AssertExpectations(t)
	})

	t.Run("SimIdNotValid", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		tokCodec := &mocks.Codec{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()

		simRepo.On("Get", mock.Anything).
			Return(nil, errors.New("sim not found")).
			Once()

		s := server.NewSimManagerServer(OrgName, simRepo,
			nil, nil, nil, nil, nil, tokCodec, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.SetPackageInUseForSim(context.TODO(), &pb.PackageRequest{
			SimId:     simId.String(),
			PackageId: packageId.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		simRepo.AssertExpectations(t)
	})

	t.Run("SimInUsePackageStillExists", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		simRepo := &mocks.SimRepo{}

		packageId := uuid.NewV4()
		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:         simId,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
				Package: sims.Package{
					Id: packageId,
				},
			}, nil).
			Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.SetPackageInUseForSim(context.TODO(), &pb.PackageRequest{
			SimId:     simId.String(),
			PackageId: packageId.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
	})

	t.Run("PackageIdNotValid", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		simRepo := &mocks.SimRepo{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:         simId,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
			}, nil).
			Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.SetPackageInUseForSim(context.TODO(), &pb.PackageRequest{
			SimId:     simId.String(),
			PackageId: "lol",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
	})

	t.Run("PackageFetchFailure", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		simRepo := &mocks.SimRepo{}

		packageId := uuid.NewV4()
		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:         simId,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
			}, nil).
			Once()

		packageRepo.On("Get", packageId).Return(nil, errors.New("fail to get package Info")).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.SetPackageInUseForSim(context.TODO(), &pb.PackageRequest{
			SimId:     simId.String(),
			PackageId: packageId.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
	})

	t.Run("SimIdAndPackageSimIdMismatch", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		simRepo := &mocks.SimRepo{}

		packageId := uuid.NewV4()
		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{Id: simId,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
			}, nil).
			Once()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{Id: packageId,
				SimId:            uuid.NewV4(),
				EndDate:          time.Now().UTC().AddDate(0, 1, 0), // next month
				IsCurrentlyInUse: false,
			}, nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.SetPackageInUseForSim(context.TODO(), &pb.PackageRequest{
			SimId:     simId.String(),
			PackageId: packageId.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
	})

	t.Run("PackageAlreadyExpired", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		simRepo := &mocks.SimRepo{}

		packageId := uuid.NewV4()
		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{Id: simId,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
			}, nil).
			Once()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{Id: packageId,
				SimId:            simId,
				EndDate:          time.Now().UTC().AddDate(0, -1, 0), // one month ago
				IsCurrentlyInUse: false,
				IsExpired:        true,
			}, nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.SetPackageInUseForSim(context.TODO(), &pb.PackageRequest{
			SimId:     simId.String(),
			PackageId: packageId.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
	})
}

func TestSimManagerServer_ToggleSimServiceStatus(t *testing.T) {
	t.Run("InvalidSimServiceStatus", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}

		simId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: "lol",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimNotFoundForSwitchingServiceOn", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(nil, errors.New("sim not found")).
			Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOn.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimNotFoundForSwitchingServiceOff", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(nil, errors.New("sim not found")).
			Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOff.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimServiceIsAlreadyOn", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:         simId,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
			}, nil).
			Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOn.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimServiceIsAlreadyOff", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:               simId,
				IsPhysical:       false,
				Status:           ukama.SimStatusServiceOff,
				ServiceOffReason: sims.ServiceOffReasonOperator,
			}, nil).
			Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOff.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("AgentFactoryFailureWhileTurningServiceOn", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:               simId,
				IsPhysical:       false,
				Status:           ukama.SimStatusServiceOff,
				ServiceOffReason: sims.ServiceOffReasonOperator,
				Package:          sims.Package{Id: uuid.NewV4()},
			}, nil).
			Once()

		agentFactory.On("GetAgentAdapter", mock.Anything).
			Return(nil, false).
			Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			agentFactory, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOn.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("AgentFactoryFailureWhileTurningServiceOff", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:         simId,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
			}, nil).
			Once()

		agentFactory.On("GetAgentAdapter", mock.Anything).
			Return(nil, false).
			Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			agentFactory, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOff.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimAgentUpdateFailureWhile TurningServiceOn", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		sim := simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:               simId,
				Iccid:            testIccid,
				IsPhysical:       false,
				Status:           ukama.SimStatusServiceOff,
				ServiceOffReason: sims.ServiceOffReasonOperator,
				Package:          sims.Package{Id: uuid.NewV4()},
				Type:             ukama.SimTypeTest,
			}, nil).
			Once().
			ReturnArguments.Get(0).(*sims.Sim)

		agentAdapter := agentFactory.On("GetAgentAdapter", sim.Type).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("Update", mock.Anything,
			mock.Anything).Return(errors.New("fail to deactivate sim on remove agent")).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			agentFactory, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOn.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimAgentUpdateFailureWhile TurningServiceOff", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		sim := simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:         simId,
				Iccid:      testIccid,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
				Type:       ukama.SimTypeTest,
			}, nil).
			Once().
			ReturnArguments.Get(0).(*sims.Sim)

		agentAdapter := agentFactory.On("GetAgentAdapter", sim.Type).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("Update", mock.Anything,
			mock.Anything).Return(errors.New("fail to deactivate sim on remove agent")).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			agentFactory, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOff.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimStatusUpdateFailureWhileTurningServiceOn", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:               simId,
				IsPhysical:       false,
				Status:           ukama.SimStatusServiceOff,
				ServiceOffReason: sims.ServiceOffReasonOperator,
				Package:          sims.Package{Id: uuid.NewV4()},
			}, nil).
			Once()

		agentAdapter := agentFactory.On("GetAgentAdapter", mock.Anything).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("Update", mock.Anything,
			mock.Anything).Return(nil).Once()

		simRepo.On("UpdateWithPackageInUseGuard", mock.Anything,
			ukama.SimStatusServiceOff, mock.Anything).
			Return(errors.New("sim status update failure")).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			agentFactory, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOn.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimStatusUpdateFailureWhileTurningServiceOff", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:         simId,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
			}, nil).
			Once()

		agentAdapter := agentFactory.On("GetAgentAdapter", mock.Anything).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("Update", mock.Anything,
			mock.Anything).Return(nil).Once()

		simRepo.On("UpdateWithStatusGuard", mock.Anything, ukama.SimStatusServiceOn,
			mock.Anything).
			Return(errors.New("sim status update failure")).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			agentFactory, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOff.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("ConcurrentToggleLosesRaceToTurnServiceOn", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		sim := simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:               simId,
				Iccid:            testIccid,
				IsPhysical:       false,
				Status:           ukama.SimStatusServiceOff,
				ServiceOffReason: sims.ServiceOffReasonOperator,
				Package:          sims.Package{Id: uuid.NewV4()},
				Type:             ukama.SimTypeTest,
			}, nil).
			Once().
			ReturnArguments.Get(0).(*sims.Sim)

		agentAdapter := agentFactory.On("GetAgentAdapter", sim.Type).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		agentAdapter.On("Update", mock.Anything, mock.Anything).Return(nil).Once()
		simRepo.On("UpdateWithPackageInUseGuard", mock.Anything,
			ukama.SimStatusServiceOff, mock.Anything).
			Return(gorm.ErrRecordNotFound).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			agentFactory, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOn.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimServiceTurnedOn", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}
		msgbusClient := &cmocks.MsgBusServiceClient{}

		simId := uuid.NewV4()

		sim := simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:               simId,
				Iccid:            testIccid,
				IsPhysical:       false,
				Status:           ukama.SimStatusServiceOff,
				ServiceOffReason: sims.ServiceOffReasonOperator,
				Package:          sims.Package{Id: uuid.NewV4()},
				Type:             ukama.SimTypeTest,
			}, nil).
			Once().
			ReturnArguments.Get(0).(*sims.Sim)

		simRepo.On("UpdateWithPackageInUseGuard", mock.Anything,
			ukama.SimStatusServiceOff, mock.Anything).
			Return(nil).Once()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything).Return([]sims.Sim{}, nil).Twice()

		agentAdapter := agentFactory.On("GetAgentAdapter", sim.Type).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		agentAdapter.On("Update", mock.Anything,
			mock.Anything).Return(nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			agentFactory, nil, nil, nil, nil, msgbusClient, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOn.String(),
		})

		assert.NoError(t, err)
		assert.NotNil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("SimServiceTurnedOff", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		agentFactory := &mocks.AgentFactory{}
		msgbusClient := &cmocks.MsgBusServiceClient{}

		simId := uuid.NewV4()

		sim := simRepo.On("Get", simId).
			Return(&sims.Sim{
				Id:         simId,
				Iccid:      testIccid,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
				Type:       ukama.SimTypeTest,
			}, nil).
			Once().
			ReturnArguments.Get(0).(*sims.Sim)

		simRepo.On("UpdateWithStatusGuard",
			mock.MatchedBy(func(s *sims.Sim) bool {
				return s.Status == ukama.SimStatusServiceOff && s.ServiceOffReason == sims.ServiceOffReasonOperator
			}), ukama.SimStatusServiceOn, mock.Anything).Return(nil).Once()

		simRepo.On("List", mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything,
			mock.Anything, mock.Anything, mock.Anything, mock.Anything, mock.Anything).Return([]sims.Sim{}, nil).Twice()

		agentAdapter := agentFactory.On("GetAgentAdapter", sim.Type).
			Return(&mocks.AgentAdapter{}, true).
			Once().
			ReturnArguments.Get(0).(*mocks.AgentAdapter)

		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		agentAdapter.On("Update", mock.Anything,
			mock.Anything).Return(nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			agentFactory, nil, nil, nil, nil, msgbusClient, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.ToggleSimServiceStatus(context.TODO(), &pb.ToggleSimServiceStatusRequest{
			SimId:  simId.String(),
			Status: ukama.SimStatusServiceOff.String(),
		})

		assert.NoError(t, err)
		assert.NotNil(t, resp)

		packageRepo.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})
}

func TestSimManagerServer_ToggleSimServiceStatusWithoutPackage(t *testing.T) {
	errDb := errors.New("connection refused")

	tests := []struct {
		name          string
		status        ukama.SimStatus
		reason        sims.ServiceOffReason
		packageEnded  bool
		agentOffErr   error
		withUpdate    bool
		newReason     sims.ServiceOffReason
		updateErr     error
		recheck       bool
		recheckErr    error
		recheckInUse  bool
		recheckReason sims.ServiceOffReason
		resume        bool
		resumeErr     error
		code          codes.Code
	}{
		{name: "PauseAfterPackagesEndedRecordsOperator",
			status: ukama.SimStatusServiceOff, reason: sims.ServiceOffReasonNoPackage,
			withUpdate: true, newReason: sims.ServiceOffReasonOperator, code: codes.OK},
		{name: "PauseNewSimRecordsOperator", status: ukama.SimStatusServiceOff,
			reason: sims.ServiceOffReasonUnknown, withUpdate: true,
			newReason: sims.ServiceOffReasonOperator, code: codes.OK},
		{name: "PauseAlreadyPausedSimRejected", status: ukama.SimStatusServiceOff,
			reason: sims.ServiceOffReasonOperator, code: codes.FailedPrecondition},
		{name: "PauseLosesRace", status: ukama.SimStatusServiceOff,
			reason: sims.ServiceOffReasonNoPackage, withUpdate: true,
			newReason: sims.ServiceOffReasonOperator, updateErr: gorm.ErrRecordNotFound,
			code: codes.FailedPrecondition},
		{name: "PauseDbError", status: ukama.SimStatusServiceOff,
			reason: sims.ServiceOffReasonNoPackage, withUpdate: true,
			newReason: sims.ServiceOffReasonOperator, updateErr: errDb,
			code: codes.Internal},
		{name: "RestorePausedSimLiftsPauseOnly", status: ukama.SimStatusServiceOn,
			reason: sims.ServiceOffReasonOperator, withUpdate: true,
			newReason: sims.ServiceOffReasonNoPackage, recheck: true,
			recheckReason: sims.ServiceOffReasonNoPackage, code: codes.OK},
		{name: "RestoreResumesSimWhosePackageWasActivatedMeanwhile",
			status: ukama.SimStatusServiceOn, reason: sims.ServiceOffReasonOperator,
			withUpdate: true, newReason: sims.ServiceOffReasonNoPackage, recheck: true,
			recheckInUse: true, recheckReason: sims.ServiceOffReasonNoPackage,
			resume: true, code: codes.OK},
		{name: "RestoreResumeLosesRace", status: ukama.SimStatusServiceOn,
			reason: sims.ServiceOffReasonOperator, withUpdate: true,
			newReason: sims.ServiceOffReasonNoPackage, recheck: true, recheckInUse: true,
			recheckReason: sims.ServiceOffReasonNoPackage, resume: true,
			resumeErr: gorm.ErrRecordNotFound, code: codes.OK},
		{name: "RestoreResumeDbError", status: ukama.SimStatusServiceOn,
			reason: sims.ServiceOffReasonOperator, withUpdate: true,
			newReason: sims.ServiceOffReasonNoPackage, recheck: true, recheckInUse: true,
			recheckReason: sims.ServiceOffReasonNoPackage, resume: true, resumeErr: errDb,
			code: codes.Internal},
		{name: "RestoreLeavesSimPausedAgainMeanwhile", status: ukama.SimStatusServiceOn,
			reason: sims.ServiceOffReasonOperator, withUpdate: true,
			newReason: sims.ServiceOffReasonNoPackage, recheck: true, recheckInUse: true,
			recheckReason: sims.ServiceOffReasonOperator, code: codes.OK},
		{name: "RestoreSimWithoutPauseRejected", status: ukama.SimStatusServiceOn,
			reason: sims.ServiceOffReasonNoPackage, code: codes.FailedPrecondition},
		{name: "RestoreNewSimWithoutPackageRejected", status: ukama.SimStatusServiceOn,
			reason: sims.ServiceOffReasonUnknown, code: codes.FailedPrecondition},
		{name: "RestoreLosesRace", status: ukama.SimStatusServiceOn,
			reason: sims.ServiceOffReasonOperator, withUpdate: true,
			newReason: sims.ServiceOffReasonNoPackage, updateErr: gorm.ErrRecordNotFound,
			code: codes.FailedPrecondition},
		{name: "RestoreRecheckDbError", status: ukama.SimStatusServiceOn,
			reason: sims.ServiceOffReasonOperator, withUpdate: true,
			newReason: sims.ServiceOffReasonNoPackage, recheck: true, recheckErr: errDb,
			code: codes.Internal},
		{name: "RestoreResumeFindsPackageEnded", status: ukama.SimStatusServiceOn,
			reason: sims.ServiceOffReasonOperator, withUpdate: true,
			newReason: sims.ServiceOffReasonNoPackage, recheck: true, recheckInUse: true,
			recheckReason: sims.ServiceOffReasonNoPackage, resume: true,
			resumeErr: sims.ErrNoPackageInUse, code: codes.OK},
		{name: "PackageEndedDuringRestoreLiftsPauseOnly",
			status: ukama.SimStatusServiceOn, reason: sims.ServiceOffReasonOperator,
			packageEnded: true, withUpdate: true,
			newReason: sims.ServiceOffReasonNoPackage, recheck: true,
			recheckReason: sims.ServiceOffReasonNoPackage, code: codes.OK},
		{name: "PackageEndedDuringRestoreThenPurchaseResumes",
			status: ukama.SimStatusServiceOn, reason: sims.ServiceOffReasonOperator,
			packageEnded: true, withUpdate: true,
			newReason: sims.ServiceOffReasonNoPackage, recheck: true, recheckInUse: true,
			recheckReason: sims.ServiceOffReasonNoPackage, resume: true, code: codes.OK},
		{name: "PackageEndedDuringRestoreAgentOffError",
			status: ukama.SimStatusServiceOn, reason: sims.ServiceOffReasonOperator,
			packageEnded: true,
			agentOffErr:  status.Error(codes.Unavailable, "agent unreachable"),
			code:         codes.Unavailable},
		{name: "PackageEndedDuringRestoreWithoutPauseRejected",
			status: ukama.SimStatusServiceOn, reason: sims.ServiceOffReasonNoPackage,
			packageEnded: true, code: codes.FailedPrecondition},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			simRepo := &mocks.SimRepo{}
			packageRepo := &mocks.PackageRepo{}
			agentFactory := &mocks.AgentFactory{}
			agentAdapter := &mocks.AgentAdapter{}
			msgbusClient := &cmocks.MsgBusServiceClient{}
			simId := uuid.NewV4()

			sim := &sims.Sim{
				Id:               simId,
				Iccid:            testIccid,
				Status:           ukama.SimStatusServiceOff,
				ServiceOffReason: tt.reason,
				Type:             ukama.SimTypeTest,
			}

			simRepo.On("Get", simId).Return(sim, nil).Once()

			if tt.packageEnded {
				sim.Package = sims.Package{Id: uuid.NewV4()}

				agentFactory.On("GetAgentAdapter", sim.Type).
					Return(agentAdapter, true).Once()
				agentAdapter.On("Update", mock.Anything,
					mock.MatchedBy(func(r client.AgentRequestData) bool {
						return r.Iccid == testIccid && r.IsServiceStatusOn
					})).Return(nil).Once()
				simRepo.On("UpdateWithPackageInUseGuard",
					mock.MatchedBy(func(s *sims.Sim) bool {
						return s.Id == simId && s.Status == ukama.SimStatusServiceOn
					}), ukama.SimStatusServiceOff, tt.reason).
					Return(sims.ErrNoPackageInUse).Once()
				agentAdapter.On("Update", mock.Anything,
					mock.MatchedBy(func(r client.AgentRequestData) bool {
						return r.Iccid == testIccid && !r.IsServiceStatusOn
					})).Return(tt.agentOffErr).Once()
			}

			if tt.withUpdate {
				simRepo.On("UpdateWithStatusGuard",
					mock.MatchedBy(func(s *sims.Sim) bool {
						return s.Id == simId && s.ServiceOffReason == tt.newReason &&
							s.Status == ukama.SimStatusUnknown
					}), ukama.SimStatusServiceOff, tt.reason).
					Return(tt.updateErr).Once()
			}

			if tt.recheck {
				recheckSim := &sims.Sim{
					Id:               simId,
					Iccid:            testIccid,
					Status:           ukama.SimStatusServiceOff,
					ServiceOffReason: tt.recheckReason,
					Type:             ukama.SimTypeTest,
				}
				if tt.recheckInUse {
					recheckSim.Package = sims.Package{Id: uuid.NewV4()}
				}

				simRepo.On("Get", simId).Return(recheckSim, tt.recheckErr).Once()
			}

			if tt.resume {
				simRepo.On("UpdateWithPackageInUseGuard",
					mock.MatchedBy(func(s *sims.Sim) bool {
						return s.Id == simId && s.Status == ukama.SimStatusServiceOn
					}), ukama.SimStatusServiceOff, tt.recheckReason).
					Return(tt.resumeErr).Once()
			}

			if tt.resume && tt.resumeErr == nil {
				simRepo.On("List", mock.Anything, mock.Anything, mock.Anything,
					mock.Anything, mock.Anything, mock.Anything, mock.Anything,
					mock.Anything, mock.Anything, mock.Anything).
					Return([]sims.Sim{}, nil).Twice()
				msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).
					Return(nil).Once()
			}

			s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
				agentFactory, nil, nil, nil, nil, msgbusClient, "", "", nil, nil,
				nil, nil, maxSimsPerSubscriber)

			resp, err := s.ToggleSimServiceStatus(context.TODO(),
				&pb.ToggleSimServiceStatusRequest{SimId: simId.String(),
					Status: tt.status.String()})

			assert.Equal(t, tt.code, status.Code(err))
			if tt.code == codes.OK {
				assert.NotNil(t, resp)
			} else {
				assert.Nil(t, resp)
			}

			simRepo.AssertExpectations(t)
			packageRepo.AssertExpectations(t)
			agentFactory.AssertExpectations(t)
			agentAdapter.AssertExpectations(t)
			msgbusClient.AssertExpectations(t)
		})
	}
}

func TestSimManagerServer_RestoreNeverTurnsOnSimWhosePackageEnded(t *testing.T) {
	mockSql, gdb := prepareTestDb(t)
	ukamaDb := ukamaDbMock{GormDb: gdb}
	agentFactory := &mocks.AgentFactory{}
	agentAdapter := &mocks.AgentAdapter{}
	msgbusClient := &cmocks.MsgBusServiceClient{}
	simId := uuid.NewV4()

	expectSim := func(reason sims.ServiceOffReason, packages *sqlmock.Rows) {
		mockSql.ExpectQuery(`^SELECT.*sims.*`).WithArgs(simId, sqlmock.AnyArg()).
			WillReturnRows(sqlmock.NewRows(
				[]string{"id", "type", "status", "service_off_reason"}).
				AddRow(simId, ukama.SimTypeTest, ukama.SimStatusServiceOff, reason))
		mockSql.ExpectQuery(`^SELECT.*packages.*`).WithArgs(simId).
			WillReturnRows(packages)
	}

	packageColumns := []string{"id", "sim_id"}

	expectSim(sims.ServiceOffReasonOperator,
		sqlmock.NewRows(packageColumns).AddRow(uuid.NewV4(), simId))

	mockSql.ExpectBegin()
	mockSql.ExpectQuery(`^SELECT "id" FROM "packages" WHERE .* FOR UPDATE$`).
		WithArgs(simId, true, 1).WillReturnRows(sqlmock.NewRows([]string{"id"}))
	mockSql.ExpectRollback()

	mockSql.ExpectBegin()
	mockSql.ExpectQuery(`^UPDATE "sims" SET`).
		WithArgs(simId, sqlmock.AnyArg(), sims.ServiceOffReasonNoPackage, simId,
			ukama.SimStatusServiceOff, sims.ServiceOffReasonOperator).
		WillReturnRows(sqlmock.NewRows([]string{"id"}).AddRow(simId))
	mockSql.ExpectCommit()

	expectSim(sims.ServiceOffReasonNoPackage, sqlmock.NewRows(packageColumns))

	agentFactory.On("GetAgentAdapter", ukama.SimTypeTest).
		Return(agentAdapter, true).Once()
	agentAdapter.On("Update", mock.Anything, mock.Anything).Return(nil).Twice()

	s := server.NewSimManagerServer(OrgName, sims.NewSimRepo(ukamaDb),
		sims.NewPackageRepo(ukamaDb), agentFactory, nil, nil, nil, nil, msgbusClient,
		"", "", nil, nil, nil, nil, maxSimsPerSubscriber)

	resp, err := s.ToggleSimServiceStatus(context.TODO(),
		&pb.ToggleSimServiceStatusRequest{SimId: simId.String(),
			Status: ukama.SimStatusServiceOn.String()})

	assert.NoError(t, err)
	assert.NotNil(t, resp)
	assert.NoError(t, mockSql.ExpectationsWereMet())
	agentAdapter.AssertExpectations(t)
	msgbusClient.AssertNotCalled(t, "PublishRequest", mock.Anything, mock.Anything)
}

func TestSimManagerServer_RemovePackageForSim(t *testing.T) {
	t.Run("PackageFound", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		msgbusClient := &cmocks.MsgBusServiceClient{}

		packageId := uuid.NewV4()
		simId := uuid.NewV4()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{Id: packageId,
				SimId:            simId,
				IsCurrentlyInUse: false,
			}, nil).Once()

		simRepo.On("Get", simId).
			Return(&sims.Sim{Id: simId,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
			}, nil).
			Once()

		packageRepo.On("Delete", packageId,
			mock.Anything).Return(nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, msgbusClient, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)
		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		resp, err := s.RemovePackageForSim(context.TODO(), &pb.PackageRequest{
			PackageId: packageId.String(),
			SimId:     simId.String(),
		})

		assert.NoError(t, err)
		assert.NotNil(t, resp)

		packageRepo.AssertExpectations(t)
		msgbusClient.AssertExpectations(t)
		simRepo.AssertExpectations(t)
	})

	t.Run("PackageDeleteError", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		simRepo := &mocks.SimRepo{}

		packageId := uuid.Nil
		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{Id: simId,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
			}, nil).
			Once()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{Id: packageId,
				SimId:            simId,
				IsCurrentlyInUse: false,
			}, nil).Once()

		packageRepo.On("Delete", packageId,
			mock.Anything).Return(gorm.ErrRecordNotFound).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.RemovePackageForSim(context.TODO(), &pb.PackageRequest{
			PackageId: packageId.String(),
			SimId:     simId.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)
		packageRepo.AssertExpectations(t)
	})

	t.Run("PackageUUIDInvalid", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}

		packageId := "1"

		s := server.NewSimManagerServer(OrgName, nil, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.RemovePackageForSim(context.TODO(), &pb.PackageRequest{
			PackageId: packageId})

		assert.Error(t, err)
		assert.Nil(t, resp)
		packageRepo.AssertExpectations(t)
	})

	t.Run("SimUUIDMismatch", func(t *testing.T) {
		packageRepo := &mocks.PackageRepo{}
		simRepo := &mocks.SimRepo{}

		packageId := uuid.Nil
		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{Id: simId,
				IsPhysical: false,
				Status:     ukama.SimStatusServiceOn,
			}, nil).
			Once()

		packageRepo.On("Get", packageId).Return(
			&sims.Package{Id: packageId,
				SimId:            simId,
				IsCurrentlyInUse: false,
			}, nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo,
			nil, nil, nil, nil, nil, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.RemovePackageForSim(context.TODO(), &pb.PackageRequest{
			PackageId: packageId.String(),
			SimId:     uuid.NewV4().String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)
		packageRepo.AssertExpectations(t)
	})
}

func TestSimManagerServer_AddPackageForSim(t *testing.T) {
	t.Run("PackageStartDateNotValid", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		packageClient := &cmocks.PackageClient{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()
		orgId := uuid.NewV4()
		startDate := "lol"

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo, nil, packageClient,
			nil, nil, nil, nil, orgId.String(), "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.AddPackageForSim(context.TODO(), &pb.AddPackageRequest{
			SimId:     simId.String(),
			PackageId: packageId.String(),
			StartDate: startDate,
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		packageClient.AssertExpectations(t)

	})

	t.Run("PackageNotActive", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		packageClient := &cmocks.PackageClient{}

		simId := uuid.NewV4()
		packageId := uuid.NewV4()
		orgId := uuid.NewV4()

		simRepo.On("Get", simId).Return(&sims.Sim{
			Id:   simId,
			Type: ukama.SimTypeTest,
		}, nil).Once()

		packageClient.On("Get", packageId.String()).Return(&cdplan.PackageInfo{
			IsActive:   false,
			Duration:   3600,
			SimType:    simTypeTest,
			DataVolume: 10,
			DataUnit:   "GB",
		}, nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo, nil, packageClient,
			nil, nil, nil, nil, orgId.String(), "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.AddPackageForSim(context.TODO(), &pb.AddPackageRequest{
			SimId:     simId.String(),
			PackageId: packageId.String(),
			StartDate: from,
		})

		assert.Error(t, err)
		assert.Nil(t, resp)
		assert.Equal(t, codes.FailedPrecondition, status.Code(err))

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		packageClient.AssertExpectations(t)
	})
}

func TestSimManagerServer_MarkPackageExpiredForSim(t *testing.T) {
	t.Run("PackageIdNotValid", func(t *testing.T) {
		simRepo := &mocks.SimRepo{}
		packageRepo := &mocks.PackageRepo{}
		packageClient := &cmocks.PackageClient{}

		simId := uuid.NewV4()
		orgId := uuid.NewV4()

		s := server.NewSimManagerServer(OrgName, simRepo, packageRepo, nil, packageClient,
			nil, nil, nil, nil, orgId.String(), "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.MarkPackageExpiredForSim(context.TODO(), &pb.PackageRequest{
			SimId:     simId.String(),
			PackageId: "lol",
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		simRepo.AssertExpectations(t)
		packageRepo.AssertExpectations(t)
		packageClient.AssertExpectations(t)
	})
}

func TestSimManagerServer_TerminateSim(t *testing.T) {
	t.Run("SimFound", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(&sims.Sim{Id: simId,
				Iccid:      testIccid,
				Status:     ukama.SimStatusServiceOff,
				Type:       ukama.SimTypeTest,
				IsPhysical: false,
			}, nil).
			Once()

		msgbusClient.On("PublishRequest", mock.Anything, mock.Anything).Return(nil).Once()

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, msgbusClient, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.TerminateSim(context.TODO(), &pb.SimRequest{
			SimId: simId.String(),
		})

		assert.NoError(t, err)
		assert.NotNil(t, resp)

		simRepo.AssertExpectations(t)
		agentFactory.AssertExpectations(t)
	})

	t.Run("SimNotFound", func(t *testing.T) {
		msgbusClient := &cmocks.MsgBusServiceClient{}
		simRepo := &mocks.SimRepo{}
		agentFactory := &mocks.AgentFactory{}

		simId := uuid.NewV4()

		simRepo.On("Get", simId).
			Return(nil, errors.New("sim not found")).
			Once()

		s := server.NewSimManagerServer(OrgName, simRepo, nil, agentFactory,
			nil, nil, nil, nil, msgbusClient, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

		resp, err := s.TerminateSim(context.TODO(), &pb.SimRequest{
			SimId: simId.String(),
		})

		assert.Error(t, err)
		assert.Nil(t, resp)

		simRepo.AssertExpectations(t)
		agentFactory.AssertExpectations(t)
	})

}

func TestSimManagerServer_GenerateSimToken(t *testing.T) {
	tokCodec := &mocks.Codec{}

	s := server.NewSimManagerServer(OrgName, nil, nil, nil,
		nil, nil, nil, tokCodec, nil, "", "", nil, nil, nil, nil, maxSimsPerSubscriber)

	t.Run("TokenGenerated", func(tt *testing.T) {
		tokCodec.On("GenerateTokenFromIccid", mock.Anything).
			Return("token_string", nil).Once()

		_, err := s.GenerateSimToken(context.TODO(),
			&pb.SimTokenRequest{Iccid: testIccid})

		assert.NoError(t, err)
	})

	t.Run("TokenNotGenerated", func(tt *testing.T) {
		tokCodec.On("GenerateTokenFromIccid", mock.Anything).
			Return("", errors.New("fail to encode token")).Once()

		_, err := s.GenerateSimToken(context.TODO(),
			&pb.SimTokenRequest{Iccid: testIccid})

		assert.Error(t, err)
	})
}

func assertList(t *testing.T, list *pb.ListSimsResponse, resp []sims.Sim) {
	for idx, sim := range list.Sims {
		assert.Equal(t, sim.Id, resp[idx].Id.String())
		assert.Equal(t, sim.Iccid, resp[idx].Iccid)
		assert.Equal(t, sim.Type, resp[idx].Type.String())
	}
}
