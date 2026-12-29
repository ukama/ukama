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
	"fmt"
	"os"
	"os/signal"
	"syscall"

	_ "time/tzdata"

	"github.com/num30/config"
	"google.golang.org/grpc"
	"gopkg.in/yaml.v3"

	"github.com/ukama/ukama/systems/common/rest/client"
	"github.com/ukama/ukama/systems/common/sql"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/node/update-manager/cmd/version"
	"github.com/ukama/ukama/systems/node/update-manager/pkg"
	"github.com/ukama/ukama/systems/node/update-manager/pkg/db"
	"github.com/ukama/ukama/systems/node/update-manager/pkg/server"

	log "github.com/sirupsen/logrus"
	ccmd "github.com/ukama/ukama/systems/common/cmd"
	ugrpc "github.com/ukama/ukama/systems/common/grpc"
	ic "github.com/ukama/ukama/systems/common/rest/client/initclient"
	copr "github.com/ukama/ukama/systems/common/rest/client/operation"
	creg "github.com/ukama/ukama/systems/common/rest/client/registry"
	pb "github.com/ukama/ukama/systems/node/update-manager/pb/gen"
	uclient "github.com/ukama/ukama/systems/node/update-manager/pkg/client"
)

const (
	operationSystemName = "operation"
	registrySystemName  = "registry"
)

var svcConf *pkg.Config

func main() {
	ccmd.ProcessVersionArgument(pkg.ServiceName, os.Args, version.Version)
	pkg.InstanceId = os.Getenv("POD_NAME")
	if pkg.InstanceId == "" {
		pkg.InstanceId = uuid.NewV4().String()
	}

	initConfig()
	gormDb := initDb()
	log.Infof("Starting %s/%s", pkg.SystemName, pkg.ServiceName)
	runGrpcServer(gormDb)
}

func initConfig() {
	svcConf = pkg.NewConfig(pkg.ServiceName)
	if err := config.NewConfReader(pkg.ServiceName).Read(svcConf); err != nil {
		log.Fatal("Error reading config ", err)
	} else if svcConf.DebugMode {
		if b, err := yaml.Marshal(svcConf); err == nil {
			log.Infof("Config:\n%s", string(b))
		}
	}
	pkg.IsDebugMode = svcConf.DebugMode
}

func initDb() sql.Db {
	log.Infof("Initializing Database")
	d := sql.NewDb(svcConf.DB, svcConf.DebugMode)
	if err := d.Init(&db.Window{}, &db.Run{}, &db.Task{}); err != nil {
		log.Fatalf("Database initialization failed: %v", err)
	}
	if err := dropWindowEndTime(d); err != nil {
		log.Fatalf("Database initialization failed: %v", err)
	}
	return d
}

// A window used to have an end time. Its column is NOT NULL and would refuse new rows.
func dropWindowEndTime(d sql.Db) error {
	migrator := d.GetGormDb().Migrator()
	if !migrator.HasColumn("windows", "end_time") {
		return nil
	}
	if err := migrator.DropColumn("windows", "end_time"); err != nil {
		return fmt.Errorf("drop windows.end_time: %w", err)
	}
	return nil
}

func runGrpcServer(gormDb sql.Db) {
	updateManager := server.NewUpdateManagerServer(svcConf.OrgName,
		db.NewWindowRepo(gormDb), db.NewRunRepo(gormDb))

	grpcSrv := ugrpc.NewGrpcServer(*svcConf.Grpc, func(s *grpc.Server) {
		pb.RegisterUpdateManagerServiceServer(s, updateManager)
	})

	grpcSrv.RegisterDependency("db", true, ugrpc.DBCheck(gormDb))

	software := uclient.NewSoftware(svcConf.SoftwareHost, svcConf.Timeout)
	defer software.Close()

	updater := server.NewUpdater(db.NewWindowRepo(gormDb), db.NewRunRepo(gormDb),
		creg.NewNodeClient(systemAddress(registrySystemName)),
		copr.NewManagerClient(systemAddress(operationSystemName),
			client.WithTimeout(svcConf.Operation.Timeout)),
		software, server.UpdaterConfig{
			WatchInterval: svcConf.Update.WatchInterval,
			LockRetry:     svcConf.Update.LockRetry,
			StatusPoll:    svcConf.Update.StatusPoll,
			LockHold:      svcConf.Update.LockHold,
		})

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	go updater.Watch(ctx)

	go grpcSrv.StartServer()

	waitForExit()
}

func systemAddress(system string) string {
	url, err := ic.GetHostAddress(ic.NewInitClient(svcConf.Http.InitClient,
		client.WithDebug(svcConf.DebugMode)),
		ic.CreateHostString(svcConf.OrgName, system), &svcConf.OrgName)
	if err != nil {
		log.Fatalf("Failed to resolve %s address: %v", system, err)
	}
	return url.String()
}

func waitForExit() {
	sigs := make(chan os.Signal, 1)
	signal.Notify(sigs, syscall.SIGINT, syscall.SIGTERM)
	sig := <-sigs
	log.Info("received signal: ", sig)
	log.Infof("exiting service %s/%s", pkg.SystemName, pkg.ServiceName)
}
