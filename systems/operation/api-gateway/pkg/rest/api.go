/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package rest

import "time"

type Window struct {
	StartsAt time.Time `json:"starts_at" validate:"required" example:"2026-12-26T01:00:00+05:00"`
	EndsAt   time.Time `json:"ends_at" validate:"required" example:"2026-12-26T04:00:00+05:00"`
}

type StartOperationRequest struct {
	Type           string   `json:"type" validate:"required" example:"RestartNode"`
	System         string   `json:"system" validate:"required" example:"node"`
	ResourceKeys   []string `json:"resource_keys" validate:"required,min=1" example:"node:uk-sa2450-tnode-v0-4e86"`
	MustBeFree     []string `json:"must_be_free" example:"node:uk-sa2450-cnode-v0-4e86"`
	RequestedBy    string   `json:"requested_by" validate:"required" example:"controller"`
	IdempotencyKey string   `json:"idempotency_key"`
	LeaseSeconds   uint32   `json:"lease_seconds"`
	Window         *Window  `json:"window,omitempty"`
}

type GetOperationRequest struct {
	Id string `json:"id" path:"id" validate:"required,uuid"`
}

type GetByResourceRequest struct {
	ResourceKey string `json:"resource_key" query:"resource_key" validate:"required"`
}

type UpdateOperationRequest struct {
	Id           string `json:"id" path:"id" validate:"required,uuid"`
	Status       string `json:"status" validate:"required,oneof=RUNNING SUCCESS FAILED" example:"RUNNING"`
	FencingToken uint64 `json:"fencing_token" validate:"required"`
	Actor        string `json:"actor" validate:"required" example:"controller"`
	Reason       string `json:"reason"`
}

type ReleaseLockRequest struct {
	Id     string `json:"id" path:"id" validate:"required,uuid"`
	Actor  string `json:"actor" query:"actor" validate:"required"`
	Reason string `json:"reason" query:"reason" validate:"required"`
}

type DeleteOperationRequest struct {
	Id    string `json:"id" path:"id" validate:"required,uuid"`
	Actor string `json:"actor" query:"actor" validate:"required"`
}

/*
 * REST response DTOs.
 *
 * Keep external REST JSON consistent with the rest of Ukama APIs:
 * snake_case at the HTTP boundary.
 *
 * Do not return protobuf messages directly from REST handlers because
 * protobuf JSON tags expose lowerCamel fields such as:
 *
 *   fencingToken
 *   resourceKey
 *   leaseExpiresAt
 *
 * REST clients should instead see:
 *
 *   fencing_token
 *   resource_key
 *   lease_expires_at
 */

type Operation struct {
	Id             string     `json:"id"`
	GroupId        string     `json:"group_id,omitempty"`
	Type           string     `json:"type"`
	System         string     `json:"system"`
	Status         string     `json:"status"`
	FencingToken   uint64     `json:"fencing_token"`
	RequestedBy    string     `json:"requested_by"`
	IdempotencyKey string     `json:"idempotency_key"`
	ResourceKey    string     `json:"resource_key"`
	LeaseExpiresAt *time.Time `json:"lease_expires_at"`
	Window         *Window    `json:"window,omitempty"`
	Error          string     `json:"error"`
	StartedAt      *time.Time `json:"started_at"`
	TerminalAt     *time.Time `json:"terminal_at"`
	CreatedAt      *time.Time `json:"created_at"`
}

type StartOperationResponse struct {
	Operations []*Operation `json:"operations"`
}

type GetOperationResponse struct {
	Operation *Operation `json:"operation"`
}

type GetByResourceResponse struct {
	Locked    bool       `json:"locked"`
	Operation *Operation `json:"operation"`
}

type UpdateOperationResponse struct {
	Operation *Operation `json:"operation"`
}
