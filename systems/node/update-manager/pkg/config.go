/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package pkg

import (
	"time"

	uconf "github.com/ukama/ukama/systems/common/config"
)

type Config struct {
	uconf.BaseConfig `mapstructure:",squash"`
	DB               *uconf.Database `default:"{}"`
	Grpc             *uconf.Grpc     `default:"{}"`
	Timeout          time.Duration   `default:"20s"`
	OrgName          string          `default:"ukama"`
	SoftwareHost     string          `default:"software:9090"`
	Http             HttpServices
	Operation        OperationServices
	Update           UpdateSettings
}

type HttpServices struct {
	InitClient string `default:"api-gateway-init:8080"`
}

type OperationServices struct {
	Timeout time.Duration `default:"5s"`
}

type UpdateSettings struct {
	WatchInterval time.Duration `default:"5m"`
	LockRetry     time.Duration `default:"1m"`
	StatusPoll    time.Duration `default:"30s"`
	LockHold      time.Duration `default:"25h"`
}

func NewConfig(name string) *Config {
	return &Config{
		DB: &uconf.Database{
			DbName: name,
		},
	}
}
