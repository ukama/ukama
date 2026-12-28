/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package operation

import (
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"net/url"
	"time"

	"github.com/go-resty/resty/v2"

	log "github.com/sirupsen/logrus"

	"github.com/ukama/ukama/systems/common/rest/client"
)

const OperationsEndpoint = "/v1/operations"

var (
	ErrBusy        = errors.New("resource busy")
	ErrNotRunnable = errors.New("operation not runnable")
	ErrUnavailable = errors.New("operation manager unavailable")
)

type BusyError struct {
	Reason string
	Err    error
}

func (e *BusyError) Error() string {
	return e.Reason
}

func (e *BusyError) Is(target error) bool {
	return target == ErrBusy
}

func (e *BusyError) Unwrap() error {
	return e.Err
}

const (
	terminateAttempts = 3
	terminateBackoff  = 500 * time.Millisecond
)

const (
	StatusPending   = "PENDING"
	StatusRunning   = "RUNNING"
	StatusSuccess   = "SUCCESS"
	StatusFailed    = "FAILED"
	StatusTimeout   = "TIMEOUT"
	StatusCancelled = "CANCELLED"
)

const TypeUpdateSoftware = "UpdateSoftware"

type Window struct {
	StartsAt time.Time `json:"starts_at"`
	EndsAt   time.Time `json:"ends_at"`
}

type OperationInfo struct {
	Id             string    `json:"id"`
	GroupId        string    `json:"group_id,omitempty"`
	Type           string    `json:"type"`
	System         string    `json:"system"`
	Status         string    `json:"status"`
	FencingToken   uint64    `json:"fencing_token"`
	RequestedBy    string    `json:"requested_by,omitempty"`
	IdempotencyKey string    `json:"idempotency_key,omitempty"`
	ResourceKey    string    `json:"resource_key"`
	LeaseExpiresAt time.Time `json:"lease_expires_at"`
	Window         *Window   `json:"window,omitempty"`
	Error          string    `json:"error,omitempty"`
	StartedAt      time.Time `json:"started_at,omitempty"`
	TerminalAt     time.Time `json:"terminal_at,omitempty"`
	CreatedAt      time.Time `json:"created_at"`
}

type StartRequest struct {
	Type           string   `json:"type"`
	System         string   `json:"system"`
	ResourceKeys   []string `json:"resource_keys"`
	MustBeFree     []string `json:"must_be_free,omitempty"`
	RequestedBy    string   `json:"requested_by,omitempty"`
	IdempotencyKey string   `json:"idempotency_key,omitempty"`
	LeaseSeconds   uint32   `json:"lease_seconds,omitempty"`
	Window         *Window  `json:"window,omitempty"`
}

type StartResponse struct {
	Operations []*OperationInfo `json:"operations,omitempty"`
}

type GetResponse struct {
	Operation *OperationInfo `json:"operation,omitempty"`
}

type UpdateRequest struct {
	Status       string `json:"status"`
	FencingToken uint64 `json:"fencing_token"`
	Actor        string `json:"actor"`
	Reason       string `json:"reason,omitempty"`
}

type ManagerClient interface {
	Start(StartRequest) (*StartResponse, error)
	Get(id string) (*OperationInfo, error)
	GetByResource(resourceKey string) (*OperationInfo, error)
	MarkRunning(id string, fencingToken uint64, actor string) (*OperationInfo, error)
	ForceUnlock(id, actor, reason string) (*OperationInfo, error)
	Complete(id string, fencingToken uint64, actor, reason string) (*OperationInfo, error)
	Fail(id string, fencingToken uint64, actor, reason string) (*OperationInfo, error)
	Delete(id, actor string) error
}

type managerClient struct {
	u       *url.URL
	R       *client.Resty
	backoff time.Duration
}

func NewManagerClient(host string, options ...client.Option) *managerClient {
	u, err := url.Parse(host)
	if err != nil {
		log.Fatalf("Can't parse %s url. Error: %v", host, err)
	}
	return &managerClient{u: u, R: client.NewResty(options...),
		backoff: terminateBackoff}
}

func (m *managerClient) Start(req StartRequest) (*StartResponse, error) {
	b, err := json.Marshal(req)
	if err != nil {
		return nil, fmt.Errorf("request marshal error: %w", err)
	}
	resp, err := m.R.Post(m.u.String()+OperationsEndpoint, b)
	if err != nil {
		var status *client.ErrorStatus
		if errors.As(err, &status) && status.StatusCode == http.StatusConflict {
			return nil, &BusyError{Reason: status.RawError.Error(), Err: err}
		}
		return nil, fmt.Errorf("StartOperation failure: %w", err)
	}
	out := &StartResponse{}
	if uerr := json.Unmarshal(resp.Body(), out); uerr != nil {
		return nil, fmt.Errorf("StartOperation deserialize: %w", uerr)
	}
	return out, nil
}

func (m *managerClient) Get(id string) (*OperationInfo, error) {
	resp, err := m.R.Get(m.u.String() + OperationsEndpoint + "/" + id)
	if err != nil {
		return nil, fmt.Errorf("GetOperation failure: %w", err)
	}
	out := &GetResponse{}
	if uerr := json.Unmarshal(resp.Body(), out); uerr != nil {
		return nil, fmt.Errorf("GetOperation deserialize: %w", uerr)
	}
	return out.Operation, nil
}

func (m *managerClient) GetByResource(resourceKey string) (*OperationInfo, error) {
	resp, err := m.R.Get(m.u.String() + OperationsEndpoint + "?resource_key=" + url.QueryEscape(resourceKey))
	if err != nil {
		return nil, fmt.Errorf("GetByResource failure: %w", err)
	}
	out := &GetResponse{}
	if uerr := json.Unmarshal(resp.Body(), out); uerr != nil {
		return nil, fmt.Errorf("GetByResource deserialize: %w", uerr)
	}
	return out.Operation, nil
}

func (m *managerClient) MarkRunning(id string, fencingToken uint64,
	actor string) (*OperationInfo, error) {
	b, err := json.Marshal(UpdateRequest{
		Status: StatusRunning, FencingToken: fencingToken, Actor: actor,
	})
	if err != nil {
		return nil, fmt.Errorf("request marshal error: %w", err)
	}
	resp, err := m.R.Patch(m.operationURL(id), b)
	if err != nil {
		return nil, fmt.Errorf("MarkRunning failure: %w", markRunningErr(err))
	}
	out := &GetResponse{}
	if uerr := json.Unmarshal(resp.Body(), out); uerr != nil {
		return nil, fmt.Errorf("MarkRunning deserialize: %w", uerr)
	}
	return out.Operation, nil
}

func markRunningErr(err error) error {
	var status *client.ErrorStatus
	var urlErr *url.Error
	switch {
	case errors.As(err, &status):
		switch status.StatusCode {
		case http.StatusNotFound, http.StatusConflict, http.StatusPreconditionFailed:
			return fmt.Errorf("%w: %w", ErrNotRunnable, err)
		case http.StatusServiceUnavailable, http.StatusGatewayTimeout:
			return fmt.Errorf("%w: %w", ErrUnavailable, err)
		}
	case errors.As(err, &urlErr):
		return fmt.Errorf("%w: %w", ErrUnavailable, err)
	}
	return err
}

func (m *managerClient) ForceUnlock(id, actor, reason string) (*OperationInfo, error) {
	q := url.Values{"actor": {actor}, "reason": {reason}}
	resp, err := m.R.Delete(m.operationURL(id) + "/lock?" + q.Encode())
	if err != nil {
		return nil, fmt.Errorf("ForceUnlock failure: %w", err)
	}
	out := &GetResponse{}
	if uerr := json.Unmarshal(resp.Body(), out); uerr != nil {
		return nil, fmt.Errorf("ForceUnlock deserialize: %w", uerr)
	}
	return out.Operation, nil
}

func (m *managerClient) Delete(id, actor string) error {
	q := url.Values{"actor": {actor}}
	if _, err := m.R.Delete(m.operationURL(id) + "?" + q.Encode()); err != nil {
		return fmt.Errorf("DeleteOperation failure: %w", err)
	}
	return nil
}

func (m *managerClient) Complete(id string, fencingToken uint64,
	actor, reason string) (*OperationInfo, error) {
	op, err := m.terminate(id, UpdateRequest{
		Status: StatusSuccess, FencingToken: fencingToken, Actor: actor, Reason: reason,
	})
	if err != nil {
		return nil, fmt.Errorf("CompleteOperation %w", err)
	}
	return op, nil
}

func (m *managerClient) Fail(id string, fencingToken uint64,
	actor, reason string) (*OperationInfo, error) {
	op, err := m.terminate(id, UpdateRequest{
		Status: StatusFailed, FencingToken: fencingToken, Actor: actor, Reason: reason,
	})
	if err != nil {
		return nil, fmt.Errorf("FailOperation %w", err)
	}
	return op, nil
}

func (m *managerClient) terminate(id string, req UpdateRequest) (*OperationInfo, error) {
	b, err := json.Marshal(req)
	if err != nil {
		return nil, fmt.Errorf("request marshal error: %w", err)
	}
	resp, err := m.patchWithRetry(m.operationURL(id), b)
	if err != nil {
		return nil, fmt.Errorf("failure: %w", err)
	}
	out := &GetResponse{}
	if uerr := json.Unmarshal(resp.Body(), out); uerr != nil {
		return nil, fmt.Errorf("deserialize: %w", uerr)
	}
	return out.Operation, nil
}

func (m *managerClient) patchWithRetry(url string, b []byte) (*resty.Response, error) {
	for attempt := 1; ; attempt++ {
		resp, err := m.R.Patch(url, b)
		if err == nil || attempt == terminateAttempts || !isRetryable(err) {
			return resp, err
		}
		time.Sleep(time.Duration(attempt) * m.backoff)
	}
}

func (m *managerClient) operationURL(id string) string {
	return m.u.String() + OperationsEndpoint + "/" + url.PathEscape(id)
}

func isRetryable(err error) bool {
	var status *client.ErrorStatus
	if errors.As(err, &status) {
		return status.StatusCode == http.StatusServiceUnavailable ||
			status.StatusCode == http.StatusGatewayTimeout
	}
	return true
}
