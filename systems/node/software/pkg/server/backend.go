/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"net/netip"
	"os"
	"strings"
	"time"

	log "github.com/sirupsen/logrus"
	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"gorm.io/gorm"
)

var errConflict = errors.New("operation conflict")
var errInvalid = errors.New("invalid request")

type backend struct {
	*SoftwareServer
	origin    string
	artifacts string
	local     bool
}

func labAddress(addr string) (string, error) {
	endpoint, err := netip.ParseAddrPort(addr)
	if err != nil || endpoint.Port() == 0 || endpoint.String() != addr ||
		!endpoint.Addr().Is4() || (!endpoint.Addr().IsPrivate() &&
		endpoint.Addr().String() != "127.0.0.1") {
		return "", errors.New("SOFTWARE_LAB_ADDR must be a private IPv4 address or 127.0.0.1 and a port")
	}
	return netip.AddrPortFrom(netip.MustParseAddr("127.0.0.1"), endpoint.Port()).String(), nil
}

// Enable plain HTTP only when the operator selects a lab interface.
// Keep operator commands on a separate loopback listener on the same port.
func (s *SoftwareServer) StartBackend(conn *gorm.DB) error {
	addr := os.Getenv("SOFTWARE_LAB_ADDR")
	if addr == "" {
		return nil
	}
	local, err := labAddress(addr)
	if err != nil {
		return err
	}
	artifacts, err := s.devArtifactDir()
	if err != nil {
		return err
	}
	if err := conn.AutoMigrate(&db.ManagedUpdate{}, &db.Repair{},
		&db.ReleaseDigest{}); err != nil {
		return err
	}
	if err := db.MigrateRepairSchema(conn); err != nil {
		return err
	}
	loopback, err := net.Listen("tcp4", local)
	if err != nil {
		return err
	}
	var devices net.Listener
	if addr != local {
		devices, err = net.Listen("tcp4", addr)
		if err != nil {
			loopback.Close()
			return err
		}
	}
	s.managed = conn
	handler := backend{SoftwareServer: s, origin: "http://" + addr, artifacts: artifacts}
	go s.runManaged(context.Background())
	if devices != nil {
		go handler.serve(devices, false)
	}
	go handler.serve(loopback, true)
	log.Warnf("software lab HTTP enabled on %s, operator on %s", addr, local)
	return nil
}

func (b backend) serve(listener net.Listener, local bool) {
	b.local = local
	server := &http.Server{
		Handler:           &b,
		MaxHeaderBytes:    8192,
		ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout:       10 * time.Second,
		WriteTimeout:      30 * time.Second,
		IdleTimeout:       30 * time.Second,
	}
	if err := server.Serve(listener); !errors.Is(err, http.ErrServerClosed) {
		log.Fatalf("software lab backend: %v", err)
	}
}

func decode(data []byte, dst any) error {
	dec := json.NewDecoder(bytes.NewReader(data))
	dec.DisallowUnknownFields()
	if dec.Decode(dst) != nil || dec.Decode(new(any)) != io.EOF {
		return errInvalid
	}
	return nil
}

func (b *backend) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	var data []byte
	var node string
	var err error

	route := r.Method + " " + r.URL.Path
	switch route {
	case "POST /v1/updates/digest", "POST /v1/updates/promote",
		"POST /v1/updates/start", "POST /v1/repairs", "GET /v1/repairs":
		if !b.local {
			w.WriteHeader(http.StatusNotFound)
			return
		}
	default:
		// The node ID selects a queue. Anyone on the lab can supply it.
		ids := r.Header.Values("X-Ukama-Node-Id")
		if len(ids) != 1 || boardOf(ids[0]) == "" {
			w.WriteHeader(http.StatusBadRequest)
			return
		}
		node = ids[0]
	}
	w.Header().Set("Cache-Control", "no-store")
	w.Header().Set("Content-Type", "application/json")
	if r.Method == http.MethodPost {
		body := http.MaxBytesReader(w, r.Body, 16384)
		data, err = io.ReadAll(body)
		if err != nil || !json.Valid(data) {
			w.WriteHeader(http.StatusBadRequest)
			return
		}
	}
	if node == "" {
		data, err = b.operator(r.Context(), route, data, r.URL.Query())
	} else if b.artifacts != "" && strings.HasPrefix(route, devArtifactRoute) {
		err = b.devArtifact(w, r, node, strings.TrimPrefix(route, devArtifactRoute))
		if err == nil {
			return
		}
	} else {
		data, err = b.device(w, route, node, data, r)
	}
	switch {
	case errors.Is(err, errInvalid):
		w.WriteHeader(http.StatusBadRequest)
	case errors.Is(err, errConflict):
		w.WriteHeader(http.StatusConflict)
	case errors.Is(err, gorm.ErrRecordNotFound):
		w.WriteHeader(http.StatusNotFound)
	case err != nil:
		log.Warnf("software backend %s: %v", route, err)
		w.WriteHeader(http.StatusServiceUnavailable)
	case len(data) == 0:
		w.WriteHeader(http.StatusNoContent)
	default:
		w.Write(data)
	}
}

func (b *backend) device(w http.ResponseWriter, route, node string,
	data []byte, r *http.Request) ([]byte, error) {

	switch route {
	case "GET /v1/updates/next":
		return b.nextUpdate(node)
	case "POST /v1/updates/result":
		return data, b.updateResult(node, data)
	case "POST /v1/updates/probe":
		return b.probe(node, data)
	case "POST /v1/repairs/result":
		return data, b.repairResult(node, data)
	case "GET /v1/repairs/next":
		job, err := b.nextRepair(node, r.URL.Query())
		if err != nil || job == nil {
			return nil, err
		}
		return job.Request, nil
	default:
		return nil, gorm.ErrRecordNotFound
	}
}
