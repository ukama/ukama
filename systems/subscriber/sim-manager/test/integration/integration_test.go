//go:build integration
// +build integration

/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package integration

import (
	"context"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
	"google.golang.org/grpc"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/credentials/insecure"
	"google.golang.org/grpc/status"

	"github.com/ukama/ukama/systems/common/config"
	"github.com/ukama/ukama/systems/common/ukama"

	rconf "github.com/num30/config"
	log "github.com/sirupsen/logrus"
	uuid "github.com/ukama/ukama/systems/common/uuid"
	pb "github.com/ukama/ukama/systems/subscriber/sim-manager/pb/gen"
)

type TestConfig struct {
	ServiceHost string        `default:"localhost:9090"`
	Queue       *config.Queue `default:"{}"`
}

var tConfig *TestConfig

func init() {
	// load config
	tConfig = &TestConfig{}

	reader := rconf.NewConfReader("integration")

	err := reader.Read(tConfig)
	if err != nil {
		log.Fatalf("Failed to read config: %v", err)
	}

	log.Info("Expected config ", "integration.yaml", " or env vars for ex: SERVICEHOST")
	log.Infof("Config: %+v\n", tConfig)
}

func Test_FullFlow(t *testing.T) {
	// prerequisites
	// In order for this to pass without errors, we need to substitute all the uuid.NewV4().String()
	// values with real co-related values coming from subscriber-registry and
	// data-plan/packages with available sims in sim-pool.

	// we need real subscriberID from subscriber-registry
	subscriberID := uuid.NewV4().String()

	// networkID should match with subscriberID
	networkID := uuid.NewV4().String()

	// we need real and active packageID from data-plan/package
	packageID := uuid.NewV4().String()

	// simType should match packageID's package SimType
	simType := "INTER_MNO_ALL"

	simToken := ""
	startDate := time.Now().UTC().AddDate(0, 0, 1) // tomorrow

	ctx, cancel := context.WithTimeout(context.Background(), time.Second*5)
	defer cancel()

	log.Infoln("Connecting to service ", tConfig.ServiceHost)
	conn, c, err := CreateSimManagerClient()
	defer conn.Close()
	if err != nil {
		assert.NoErrorf(t, err, "did not connect: %+v\n", err)
		return
	}

	simResp := &pb.SimResponse{}

	t.Run("AllocateSim", func(t *testing.T) {
		var err error

		simResp, err = c.AllocateSim(ctx, &pb.AllocateSimRequest{
			SubscriberId: subscriberID,
			NetworkId:    networkID,
			PackageId:    packageID,
			SimToken:     simToken,
			SimType:      simType,
		})

		assert.NoError(t, err)
	})

	t.Run("GetSim", func(t *testing.T) {
		_, err := c.GetSim(ctx, &pb.SimRequest{
			SimId: simResp.Sim.Id,
		})

		assert.NoError(t, err)
	})

	t.Run("ToggleSimStatus", func(t *testing.T) {
		_, err := c.ToggleSimServiceStatus(ctx, &pb.ToggleSimServiceStatusRequest{
			SimId:  simResp.Sim.Id,
			Status: ukama.SimStatusServiceOn.String(),
		})

		assert.Equal(t, codes.FailedPrecondition, status.Code(err))
	})

	t.Run("GetSimsBySubscriber", func(t *testing.T) {
		_, err := c.GetSimsBySubscriber(ctx, &pb.GetSimsBySubscriberRequest{
			SubscriberId: subscriberID,
		})

		assert.NoError(t, err)
	})

	t.Run("GetSimsByNetwork", func(t *testing.T) {
		_, err := c.GetSimsByNetwork(ctx, &pb.GetSimsByNetworkRequest{
			NetworkId: networkID,
		})

		assert.NoError(t, err)
	})

	t.Run("AddPackageForSim", func(t *testing.T) {
		_, err := c.AddPackageForSim(ctx, &pb.AddPackageRequest{
			SimId:     simResp.Sim.Id,
			PackageId: packageID,
		})

		assert.NoError(t, err)
	})

	t.Run("AddPackageForSimWithStartDate", func(t *testing.T) {
		_, err := c.AddPackageForSim(ctx, &pb.AddPackageRequest{
			SimId:     simResp.Sim.Id,
			PackageId: packageID,
			StartDate: startDate.Format(time.RFC3339),
		})

		assert.NoError(t, err)
	})

	pkgResp := &pb.GetPackagesForSimResponse{}
	t.Run("GetPackagesBySim", func(t *testing.T) {
		var err error
		pkgResp, err = c.GetPackagesForSim(ctx, &pb.GetPackagesForSimRequest{
			SimId: simResp.Sim.Id,
		})

		assert.NoError(t, err)
	})

	t.Run("RemovePackageInUseIsRefused", func(t *testing.T) {
		_, err := c.RemovePackageForSim(ctx, &pb.PackageRequest{
			SimId:     simResp.Sim.Id,
			PackageId: pkgResp.Packages[0].Id,
		})

		assert.Equal(t, codes.FailedPrecondition, status.Code(err))
	})

	t.Run("ToggleSimStatus", func(t *testing.T) {
		_, err := c.ToggleSimServiceStatus(ctx, &pb.ToggleSimServiceStatusRequest{
			SimId:  simResp.Sim.Id,
			Status: ukama.SimStatusServiceOff.String(),
		})

		assert.NoError(t, err)
	})

	t.Run("TerminateSim", func(t *testing.T) {
		_, err := c.TerminateSim(ctx, &pb.SimRequest{
			SimId: simResp.Sim.Id,
		})

		assert.NoError(t, err)
	})
}

func CreateSimManagerClient() (*grpc.ClientConn, pb.SimManagerServiceClient, error) {
	log.Infoln("Connecting to Sim Manager ", tConfig.ServiceHost)

	context, cancel := context.WithTimeout(context.Background(), time.Second*3)
	defer cancel()

	conn, err := grpc.DialContext(context, tConfig.ServiceHost,
		grpc.WithTransportCredentials(insecure.NewCredentials()))
	if err != nil {
		return nil, nil, err
	}

	c := pb.NewSimManagerServiceClient(conn)

	return conn, c, nil
}
