/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package server

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"encoding/json"
	"errors"
	"io"
	"net"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"time"

	log "github.com/sirupsen/logrus"
	"gorm.io/gorm"
)

type resultListener struct {
	store *gorm.DB
}

func (l resultListener) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	var event result
	if r.TLS == nil || len(r.TLS.VerifiedChains) == 0 {
		w.WriteHeader(http.StatusForbidden)
		return
	}

	raw, err := io.ReadAll(http.MaxBytesReader(w, r.Body, 16384))
	if err != nil || decodeRecord(raw, &event) != nil ||
		!resultFields(raw, 15) || event.NodeID == "" ||
		event.OperationID == "" {
		w.WriteHeader(http.StatusBadRequest)
		return
	}

	// Only a uniquely identified node can attest to its own result.
	names := r.TLS.VerifiedChains[0][0].DNSNames
	if len(names) != 1 || !strings.EqualFold(names[0], event.NodeID) {
		w.WriteHeader(http.StatusForbidden)
		return
	}

	ctx, cancel := context.WithTimeout(r.Context(), 10*time.Second)
	defer cancel()
	err = l.store.WithContext(ctx).Transaction(event.persist)
	if errors.Is(err, errResultConflict) {
		w.WriteHeader(http.StatusConflict)
		return
	}
	if err != nil {
		log.Errorf("store update result: %v", err)
		w.WriteHeader(http.StatusServiceUnavailable)
		return
	}

	w.Header().Set("Content-Type", "application/json")
	if err = json.NewEncoder(w).Encode(event.receipt); err != nil {
		log.Warnf("send update receipt: %v", err)
	}
}

func StartResults(ctx context.Context, store *gorm.DB,
	root, addr string) error {
	var clients = x509.NewCertPool()
	var mux = http.NewServeMux()
	if addr == "" {
		addr = ":9443"
	}
	ca, err := os.ReadFile(filepath.Join(root, "nodes-ca.crt"))
	if err != nil {
		return err
	}
	if !clients.AppendCertsFromPEM(ca) {
		return errors.New("invalid node certificate authority")
	}

	cert, err := tls.LoadX509KeyPair(filepath.Join(root, "results.crt"),
		filepath.Join(root, "results.key"))
	if err != nil {
		return err
	}

	mux.Handle("POST /v1/update/results", resultListener{store: store})
	srv := &http.Server{
		Handler:           mux,
		ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout:       15 * time.Second,
		WriteTimeout:      30 * time.Second,
		IdleTimeout:       30 * time.Second,
		MaxHeaderBytes:    8192,
		TLSConfig: &tls.Config{
			MinVersion:   tls.VersionTLS12,
			Certificates: []tls.Certificate{cert},
			ClientCAs:    clients,
			ClientAuth:   tls.RequireAndVerifyClientCert,
		},
	}
	listener, err := net.Listen("tcp", addr)
	if err != nil {
		return err
	}
	go func() {
		err := srv.ServeTLS(listener, "", "")
		if err != nil && !errors.Is(err, http.ErrServerClosed) {
			log.Fatal("update result listener: ", err)
		}
	}()
	go func() {
		<-ctx.Done()
		stop, cancel := context.WithTimeout(context.Background(),
			15*time.Second)
		defer cancel()
		if err := srv.Shutdown(stop); err != nil {
			log.Warnf("stop result listener: %v", err)
		}
	}()
	return nil
}
