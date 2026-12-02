/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package pkg

import (
	"testing"
	"time"

	"github.com/stretchr/testify/assert"
)

func TestNewConfig(t *testing.T) {
	c := NewConfig(ServiceName)

	assert.Equal(t, ServiceName, c.DB.DbName)
	assert.Equal(t, 5*time.Second, c.MsgClient.Timeout)
	assert.ElementsMatch(t, []string{
		"event.cloud.local.{{ .Org}}.registry.node.node.create",
		"event.cloud.local.{{ .Org}}.registry.node.node.delete",
		"event.node.local.{{ .Org}}.messaging.mesh.config.create",
	}, c.MsgClient.ListenerRoutes)
	assert.Equal(t, 5*time.Second, c.Operation.Timeout)
	assert.Equal(t, uint32(1800), c.Operation.LeaseSecs)
	assert.NotNil(t, c.Service)
}
