/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2027-present, Ukama Inc.
 */

package sql

import (
	"context"
	"database/sql"
	"database/sql/driver"
	"errors"
	"fmt"
	"io"
	"net"
	"testing"

	"github.com/jackc/pgconn"
	"github.com/jackc/pgx/v5/pgproto3"
	"github.com/stretchr/testify/assert"
	"gorm.io/gorm"

	pgconnv5 "github.com/jackc/pgx/v5/pgconn"
)

func connectError(t *testing.T) error {
	t.Helper()

	config, err := pgconnv5.ParseConfig("host=127.0.0.1 port=5432 user=sim")
	assert.NoError(t, err)

	config.DialFunc = func(ctx context.Context, network, addr string) (net.Conn, error) {
		client, server := net.Pipe()

		go func() {
			defer func() { _ = server.Close() }()

			backend := pgproto3.NewBackend(server, server)
			if _, err := backend.ReceiveStartupMessage(); err != nil {
				return
			}

			backend.Send(&pgproto3.ErrorResponse{Severity: "FATAL", Code: "55000",
				Message: "database is not currently accepting connections"})
			_ = backend.Flush()
		}()

		return client, nil
	}

	_, err = pgconnv5.ConnectConfig(context.TODO(), config)
	assert.Error(t, err)

	return err
}

func TestIsTransientError(t *testing.T) {
	wrap := func(err error) error {
		return fmt.Errorf("sim store: %w", err)
	}

	cases := []struct {
		name string
		err  error
		want bool
	}{
		{"Nil", nil, false},
		{"Other", errors.New("boom"), false},
		{"NotFound", wrap(gorm.ErrRecordNotFound), false},
		{"UniqueViolation", wrap(&pgconnv5.PgError{Code: "23505"}), false},
		{"CheckViolation", wrap(&pgconnv5.PgError{Code: "23514"}), false},
		{"UniqueViolationV4", wrap(&pgconn.PgError{Code: "23505"}), false},
		{"ConnectionFailure", wrap(&pgconnv5.PgError{Code: "08006"}), true},
		{"ConnectionDoesNotExist", wrap(&pgconnv5.PgError{Code: "08003"}), true},
		{"ConnectionFailureV4", wrap(&pgconn.PgError{Code: "08006"}), true},
		{"AdminShutdown", wrap(&pgconnv5.PgError{Code: "57P01"}), true},
		{"CrashShutdown", wrap(&pgconnv5.PgError{Code: "57P02"}), true},
		{"CannotConnectNow", wrap(&pgconnv5.PgError{Code: "57P03"}), true},
		{"TooManyConnections", wrap(&pgconnv5.PgError{Code: "53300"}), true},
		{"SerializationFailure", wrap(&pgconnv5.PgError{Code: "40001"}), true},
		{"DeadlockDetected", wrap(&pgconnv5.PgError{Code: "40P01"}), true},
		{"ConnectRefusedByServer", wrap(connectError(t)), true},
		{"DialFailed", wrap(&net.OpError{Op: "dial", Net: "tcp",
			Err: errors.New("connection refused")}), true},
		{"BadConn", wrap(driver.ErrBadConn), true},
		{"ConnDone", wrap(sql.ErrConnDone), true},
		{"UnexpectedEOF", wrap(io.ErrUnexpectedEOF), true},
		{"DeadlineExceeded", wrap(context.DeadlineExceeded), true},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			assert.Equal(t, tc.want, IsTransientError(tc.err))
		})
	}
}
