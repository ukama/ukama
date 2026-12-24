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
	"crypto/ed25519"
	"crypto/tls"
	"crypto/x509"
	"encoding/hex"
	"encoding/json"
	"encoding/pem"
	"errors"
	"io"
	"net"
	"net/http"
	"os"
	"strings"
	"time"

	log "github.com/sirupsen/logrus"
	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"gorm.io/gorm"
)

var errConflict = errors.New("operation conflict")
var errInvalid = errors.New("invalid request")

type backend struct {
	*SoftwareServer
	key ed25519.PrivateKey
}

func signingKey(path string) (ed25519.PrivateKey, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	block, rest := pem.Decode(data)
	if block == nil || len(bytes.TrimSpace(rest)) != 0 {
		return nil, errors.New("expected a single PKCS8 key")
	}
	private, err := x509.ParsePKCS8PrivateKey(block.Bytes)
	if err != nil {
		return nil, err
	}
	key, ok := private.(ed25519.PrivateKey)
	if !ok {
		return nil, errors.New("expected Ed25519 signing key")
	}
	return key, nil
}

// A dedicated listener keeps recovery independent of the node's Mesh.
func (s *SoftwareServer) StartBackend(conn *gorm.DB) error {
	addr := os.Getenv("SOFTWARE_BACKEND_ADDR")
	if addr == "" {
		return nil
	}
	key, err := signingKey(os.Getenv("SOFTWARE_BACKEND_SIGNING_KEY"))
	if err != nil {
		return err
	}
	cert, err := tls.LoadX509KeyPair(os.Getenv("SOFTWARE_BACKEND_CERT"),
		os.Getenv("SOFTWARE_BACKEND_KEY"))
	if err != nil {
		return err
	}
	ca, err := os.ReadFile(os.Getenv("SOFTWARE_BACKEND_CA"))
	if err != nil {
		return err
	}
	pool := x509.NewCertPool()
	if !pool.AppendCertsFromPEM(ca) {
		return errors.New("cannot load backend client CA")
	}
	if err := conn.AutoMigrate(&db.ManagedUpdate{}, &db.Repair{},
		&db.ReleaseDigest{}); err != nil {
		return err
	}
	listener, err := net.Listen("tcp", addr)
	if err != nil {
		return err
	}
	s.managed = conn
	server := &http.Server{
		Handler: &backend{SoftwareServer: s, key: key},
		TLSConfig: &tls.Config{
			MinVersion:   tls.VersionTLS12,
			ClientCAs:    pool,
			ClientAuth:   tls.RequireAndVerifyClientCert,
			Certificates: []tls.Certificate{cert},
		},
		MaxHeaderBytes:    8192,
		ReadHeaderTimeout: 5 * time.Second,
		ReadTimeout:       10 * time.Second,
		WriteTimeout:      15 * time.Second,
		IdleTimeout:       30 * time.Second,
	}
	go s.runManaged(context.Background())
	go func() {
		err := server.ServeTLS(listener, "", "")
		if !errors.Is(err, http.ErrServerClosed) {
			log.Fatalf("software backend: %v", err)
		}
	}()
	return nil
}

// Each certificate has one role in one organization. No identity headers.
func (b *backend) identity(r *http.Request) (string, bool) {
	if r.TLS == nil || len(r.TLS.VerifiedChains) == 0 {
		return "", false
	}
	cert := r.TLS.VerifiedChains[0][0]
	if len(cert.URIs) != 1 || b.orgName == "" {
		return "", false
	}
	prefix := "ukama://" + b.orgName + "/"
	uri := cert.URIs[0].String()
	if uri == prefix+"operator" {
		return "", true
	}
	raw, ok := strings.CutPrefix(uri, prefix+"node/")
	id, err := ukama.ValidateNodeId(raw)
	if !ok || err != nil || id.String() != raw {
		return "", false
	}
	return raw, false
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
	var err error

	node, operator := b.identity(r)
	if node == "" && !operator {
		w.WriteHeader(http.StatusForbidden)
		return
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
	route := r.Method + " " + r.URL.Path
	if operator {
		data, err = b.operator(route, data, r.URL.Query())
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
		sig := hex.EncodeToString(job.Signature)
		w.Header().Set("X-Ukama-Signature", sig)
		return job.Request, nil
	default:
		return nil, gorm.ErrRecordNotFound
	}
}
