/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package main

import (
	"context"
	"encoding/json"
	"os"
	"strings"

	"github.com/num30/config"

	"github.com/ukama/ukama/systems/node/software/pkg/server"
	"github.com/ukama/ukama/systems/node/software/providers"
	"gopkg.in/yaml.v3"

	epb "github.com/ukama/ukama/systems/common/pb/gen/events"
	"github.com/ukama/ukama/systems/node/software/pkg"

	mb "github.com/ukama/ukama/systems/common/msgBusServiceClient"
	"github.com/ukama/ukama/systems/common/sql"
	"github.com/ukama/ukama/systems/node/software/cmd/version"

	"github.com/ukama/ukama/systems/common/rest/client"
	hubclient "github.com/ukama/ukama/systems/common/rest/client/hub"
	ic "github.com/ukama/ukama/systems/common/rest/client/initclient"
	copr "github.com/ukama/ukama/systems/common/rest/client/operation"
	creg "github.com/ukama/ukama/systems/common/rest/client/registry"
	pb "github.com/ukama/ukama/systems/node/software/pb/gen"
	swclient "github.com/ukama/ukama/systems/node/software/pkg/client"
	"github.com/ukama/ukama/systems/node/software/pkg/db"

	log "github.com/sirupsen/logrus"
	ccmd "github.com/ukama/ukama/systems/common/cmd"
	ugrpc "github.com/ukama/ukama/systems/common/grpc"
	"github.com/ukama/ukama/systems/common/uuid"
	"google.golang.org/grpc"
)

const operationSystemName = "operation"
const registrySystemName = "registry"

var svcConf *pkg.Config

func main() {
	ccmd.ProcessVersionArgument(pkg.ServiceName, os.Args, version.Version)
	pkg.InstanceId = os.Getenv("POD_NAME")
	initConfig()
	cDb := initDb()
	runGrpcServer(cDb)
	log.Infof("Starting %s", pkg.ServiceName)
}

func initConfig() {
	svcConf = pkg.NewConfig(pkg.ServiceName)
	err := config.NewConfReader(pkg.ServiceName).Read(svcConf)
	if err != nil {
		log.Fatal("Error reading config ", err)
	} else if svcConf.DebugMode {
		b, err := yaml.Marshal(svcConf)
		if err != nil {
			log.Infof("Config:\n%s", string(b))
		}
	}

	raw := os.Getenv("NODEGWIPS")
	if raw == "" {
		raw = os.Getenv("NODEGWIPs")
	}
	if raw != "" {
		raw = strings.TrimSpace(raw)
		// Trim surrounding quotes (e.g. from docker-compose:
		// NODEGWIPS='["0.0.0.0", "1.1.1.1"]')
		raw = strings.TrimPrefix(raw, "'")
		raw = strings.TrimSuffix(raw, "'")
		raw = strings.TrimPrefix(raw, "\"")
		raw = strings.TrimSuffix(raw, "\"")
		raw = strings.TrimSpace(raw)

		var ips []string
		if err := json.Unmarshal([]byte(raw), &ips); err != nil {
			ips = strings.Split(raw, ",")
			for i := range ips {
				ips[i] = strings.TrimSpace(strings.Trim(ips[i], "\"'"))
			}
		}
		if len(ips) > 0 {
			svcConf.NodeGwIPs = ips
		}
	}
	svcConf.MsgClient.ListenerRoutes = append(svcConf.MsgClient.ListenerRoutes,
		pkg.FeederResultRoute(svcConf.OrgName))
	pkg.IsDebugMode = svcConf.DebugMode
}

func initDb() sql.Db {
	log.Infof("Initializing Database")
	d := sql.NewDb(svcConf.DB, svcConf.DebugMode)

	err := d.Init(&db.App{}, &db.Node{}, &db.Software{}, &db.ReleaseCatalog{},
		&db.AppDesiredRelease{})
	if err != nil {
		log.Fatalf("Database initialization failed. Error: %v", err)
	}
	return d
}

func runGrpcServer(gormdb sql.Db) {
	instanceId := os.Getenv("POD_NAME")
	if instanceId == "" {
		/* used on local machines */
		inst := uuid.NewV4()
		instanceId = inst.String()
	}

	mbClient := mb.NewMsgBusClient(svcConf.MsgClient.Timeout, svcConf.OrgName,
		pkg.SystemName, pkg.ServiceName, instanceId, svcConf.Queue.Uri,
		svcConf.Service.Uri, svcConf.MsgClient.Host, svcConf.MsgClient.Exchange,
		svcConf.MsgClient.ListenQueue, svcConf.MsgClient.PublishQueue,
		svcConf.MsgClient.RetryCount, svcConf.MsgClient.ListenerRoutes)

	log.Debugf("MessageBus Client is %+v", mbClient)

	operationUrl, err := ic.GetHostAddress(ic.NewInitClient(svcConf.Http.InitClient,
		client.WithDebug(svcConf.DebugMode)),
		ic.CreateHostString(svcConf.OrgName, operationSystemName), &svcConf.OrgName)
	if err != nil {
		log.Fatalf("Failed to resolve operation address: %v", err)
	}
	opMgr := copr.NewManagerClient(operationUrl.String(),
		client.WithTimeout(svcConf.Operation.Timeout))
	opMon := swclient.NewOperationMonitor(svcConf.Operation.MonitorHost,
		svcConf.Operation.Timeout)

	registryUrl, err := ic.GetHostAddress(ic.NewInitClient(svcConf.Http.InitClient,
		client.WithDebug(svcConf.DebugMode)),
		ic.CreateHostString(svcConf.OrgName, registrySystemName), &svcConf.OrgName)
	if err != nil {
		log.Fatalf("Failed to resolve registry address: %v", err)
	}
	nodeClient := creg.NewNodeClient(registryUrl.String())

	releaseRepo := db.NewReleaseRepo(gormdb)
	hub := hubclient.NewHubClient(svcConf.Http.HubHost)

	softServer := server.NewSoftwareServer(svcConf.OrgName, db.NewSoftwareRepo(gormdb),
		db.NewAppRepo(gormdb), db.NewNodeRepo(gormdb), releaseRepo, hub,
		providers.NewHealthClientProvider(svcConf.Health),
		mbClient, svcConf.DebugMode, svcConf.NodeGwIPs,
		opMgr, opMon, svcConf.Operation.LeaseSecs, svcConf.Operation.DeadlineSecs, nodeClient)
	if err := softServer.StartBackend(gormdb.GetGormDb(),
		svcConf.Http.HubHost); err != nil {
		log.Fatalf("Software backend startup failed: %v", err)
	}
	eventServer := server.NewSoftwareEventServer(svcConf.OrgName, softServer)

	grpcServer := ugrpc.NewGrpcServer(*svcConf.Grpc, func(s *grpc.Server) {
		pb.RegisterSoftwareServiceServer(s, softServer)
		pb.RegisterNodeReportsServer(s, softServer)
		epb.RegisterEventNotificationServiceServer(s, eventServer)

	})

	grpcServer.RegisterDependency("db", true, ugrpc.DBCheck(gormdb))
	grpcServer.RegisterDependency("msgclient", true,
		ugrpc.MsgClientCheck(svcConf.MsgClient.Host))

	go grpcServer.StartServer()

	go msgBusListener(mbClient)

	softServer.ResumeInProgressUpdates()
	go softServer.RunReleaseReconcile(context.Background(), svcConf.ReconcileInterval)

	waitForExit()
}

func msgBusListener(m mb.MsgBusServiceClient) {

	if err := m.Register(); err != nil {
		log.Fatalf("Failed to register to Message Client Service. Error %s", err.Error())
	}

	if err := m.Start(); err != nil {
		log.Fatalf("Failed to start to Message Client Service routine for service %s. "+
			"Error %s", pkg.ServiceName, err.Error())
	}
}

func waitForExit() {
	sigs := make(chan os.Signal, 1)
	done := make(chan bool, 1)
	go func() {

		sig := <-sigs
		log.Info(sig)
		done <- true
	}()

	log.Debug("awaiting terminate/interrrupt signal")
	<-done
	log.Infof("exiting service %s", pkg.ServiceName)
}
