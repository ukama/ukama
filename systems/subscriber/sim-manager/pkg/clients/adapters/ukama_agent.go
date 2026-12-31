/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

//TODO: add unit tests.

package adapters

import (
	"context"
	"time"

	"github.com/ukama/ukama/systems/common/rest/client"

	cuk "github.com/ukama/ukama/systems/common/rest/client/ukamaagent"
)

type UkamaAgentAdaper struct {
	host    string
	isDebug bool
	client  cuk.UkamaAgentClient
}

func NewUkamaAgentAdapter(ukamaAgentHost string, timeout time.Duration,
	debug bool) (*UkamaAgentAdaper, error) {
	c := cuk.NewUkamaAgentClient(ukamaAgentHost, client.WithTimeout(timeout))

	return &UkamaAgentAdaper{
		host:    ukamaAgentHost,
		isDebug: debug,
		client:  c,
	}, nil
}

func (u *UkamaAgentAdaper) BindSim(ctx context.Context,
	req client.AgentRequestData) (any, error) {
	// think of how to use ctx with restclient
	return u.client.CreateProfile(req)
}

func (u *UkamaAgentAdaper) GetSim(ctx context.Context, iccid string) (any, error) {
	// think of how to use ctx with restclient
	return u.client.GetSimInfo(iccid)
}

func (u *UkamaAgentAdaper) GetUsages(ctx context.Context, iccid string,
	simPackageIds []string, cdrType, from, to, region string) (any, any, error) {
	// think of how to use ctx with restclient
	return u.client.GetUsages(iccid, simPackageIds, cdrType, from, to, region)
}

func (u *UkamaAgentAdaper) ActivateSim(ctx context.Context,
	req client.AgentRequestData) error {
	return nil
}

func (u *UkamaAgentAdaper) DeactivateSim(ctx context.Context,
	req client.AgentRequestData) error {
	return nil
}

func (u *UkamaAgentAdaper) UpdatePackage(ctx context.Context,
	req client.AgentRequestData) error {
	// think of how to use ctx with restclient
	return u.client.UpdatePackage(req)
}

func (u *UkamaAgentAdaper) Update(ctx context.Context,
	req client.AgentRequestData) error {
	// think of how to use ctx with restclient
	return u.client.Update(req)
}

func (u *UkamaAgentAdaper) TerminateSim(ctx context.Context,
	req client.AgentRequestData) error {
	// think of how to use ctx with restclient
	return u.client.DeleteProfile(req)
}

func (t *UkamaAgentAdaper) Close() {
}
