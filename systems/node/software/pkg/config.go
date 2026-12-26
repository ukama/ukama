/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package pkg

import (
	"time"

	uconf "github.com/ukama/ukama/systems/common/config"
	evt "github.com/ukama/ukama/systems/common/events"
)

type Config struct {
	uconf.BaseConfig  `mapstructure:",squash"`
	DB                *uconf.Database  `default:"{}"`
	Grpc              *uconf.Grpc      `default:"{}"`
	Queue             *uconf.Queue     `default:"{}"`
	Timeout           time.Duration    `default:"20s"`
	MsgClient         *uconf.MsgClient `default:"{}"`
	OrgName           string           `default:"ukama"`
	WimsiHost         string           `default:"http://wimsi:8080"`
	Health            string           `default:"health:9090"`
	NodeGwIPs         []string         `default:"[]"`
	Service           *uconf.Service
	Operation         OperationServices
	Http              HttpServices
	ReconcileInterval time.Duration `default:"5m"`
}

// Allow time for package installation, trial, observation and the next health report.
type OperationServices struct {
	MonitorHost  string        `default:"operation-monitor:9090"`
	Timeout      time.Duration `default:"5s"`
	LeaseSecs    uint32        `default:"3600"`
	DeadlineSecs uint32        `default:"3540"`
}

// HttpServices holds direct HTTP endpoints. Hub is a global system, so its
// api-gateway host is passed directly (env HTTP_HUBHOST), not via init-client.
type HttpServices struct {
	HubHost    string `default:"http://api-gateway-hub:8080"`
	InitClient string `default:"api-gateway-init:8080"`
}

// Node Feeder uses the organization from the request target verbatim.
func FeederResultRoute(org string) string {
	return "event.cloud.local." + org + ".messaging.nodefeeder.request.result"
}

func NewConfig(name string) *Config {
	return &Config{
		DB: &uconf.Database{
			DbName: name,
		},
		Health:  "health:9090",
		Service: uconf.LoadServiceHostConfig(name),
		MsgClient: &uconf.MsgClient{
			Timeout: 7 * time.Second,
			ListenerRoutes: []string{
				evt.NodeStateEventRoutingKey[evt.NodeStateEventOnline],
				evt.NodeStateEventRoutingKey[evt.NodeStateEventDelete],
				"event.cloud.global.{{ .Org}}.hub.distributor.app.chunkready",
				"event.cloud.global.{{ .Org}}.hub.artifactmanager.app.uploaded",
				"event.cloud.local.{{ .Org}}.node.health.apps.changed",
			},
		},
	}
}
