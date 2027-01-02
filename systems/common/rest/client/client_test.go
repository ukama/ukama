/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */

package client

import (
	"context"
	"crypto/tls"
	"crypto/x509"
	"errors"
	"fmt"
	"io"
	"net"
	"net/http"
	"net/url"
	"reflect"
	"testing"
	"time"

	"github.com/stretchr/testify/assert"

	crest "github.com/ukama/ukama/systems/common/rest"
)

type customError struct {
	Message string `json:"message"`
}

func (e customError) Error() string {
	return e.Message
}

func TestNewResty(t *testing.T) {
	t.Run("Defaults", func(t *testing.T) {
		r := NewResty()

		assert.False(t, r.C.Debug)
		assert.Equal(t, time.Duration(0), r.C.GetClient().Timeout)
		assert.Equal(t, reflect.TypeOf(crest.ErrorResponse{}), r.C.Error)
		assert.Empty(t, r.C.Header.Get("Authorization"))
		assert.Empty(t, r.C.Header.Get("Content-Type"))
		assert.Empty(t, r.C.Header.Get("Accept"))
	})

	t.Run("WithDebug", func(t *testing.T) {
		assert.True(t, NewResty(WithDebug(true)).C.Debug)
		assert.False(t, NewResty(WithDebug(false)).C.Debug)
	})

	t.Run("WithBearer", func(t *testing.T) {
		r := NewResty(WithBearer("secret"))

		assert.Equal(t, "Bearer secret", r.C.Header.Get("Authorization"))
	})

	t.Run("WithError", func(t *testing.T) {
		r := NewResty(WithError(customError{}))

		assert.Equal(t, reflect.TypeOf(customError{}), r.C.Error)
	})

	t.Run("WithContentTypeJSON", func(t *testing.T) {
		r := NewResty(WithContentTypeJSON())

		assert.Equal(t, "application/json", r.C.Header.Get("Content-Type"))
		assert.Equal(t, "application/json", r.C.Header.Get("Accept"))
	})

	t.Run("WithTimeout", func(t *testing.T) {
		r := NewResty(WithTimeout(3 * time.Second))

		assert.Equal(t, 3*time.Second, r.C.GetClient().Timeout)
	})

	t.Run("CombinedOptions", func(t *testing.T) {
		r := NewResty(WithDebug(true), WithBearer("secret"), WithTimeout(time.Second))

		assert.True(t, r.C.Debug)
		assert.Equal(t, "Bearer secret", r.C.Header.Get("Authorization"))
		assert.Equal(t, time.Second, r.C.GetClient().Timeout)
		assert.Equal(t, reflect.TypeOf(crest.ErrorResponse{}), r.C.Error)
	})
}

func TestIsRetryableError(t *testing.T) {
	statusError := func(code int) error {
		return fmt.Errorf("rest api failure: %w",
			&ErrorStatus{StatusCode: code, RawError: errors.New("remote error")})
	}

	urlError := func(cause error) error {
		return fmt.Errorf("get package: %w", &url.Error{Op: "Get",
			URL: "http://dataplan", Err: cause})
	}

	cases := []struct {
		name string
		err  error
		want bool
	}{
		{"Nil", nil, false},
		{"Other", errors.New("boom"), false},
		{"BadRequest", statusError(http.StatusBadRequest), false},
		{"NotFound", statusError(http.StatusNotFound), false},
		{"Conflict", statusError(http.StatusConflict), false},
		{"TooManyRequests", statusError(http.StatusTooManyRequests), true},
		{"InternalServerError", statusError(http.StatusInternalServerError), true},
		{"BadGateway", statusError(http.StatusBadGateway), true},
		{"ServiceUnavailable", statusError(http.StatusServiceUnavailable), true},
		{"GatewayTimeout", statusError(http.StatusGatewayTimeout), true},
		{"ConnectionRefused", urlError(&net.OpError{Op: "dial", Net: "tcp",
			Err: errors.New("connection refused")}), true},
		{"DnsLookupFailed", urlError(&net.DNSError{Err: "no such host",
			Name: "dataplan", IsNotFound: true}), true},
		{"ClientTimeout", urlError(context.DeadlineExceeded), true},
		{"ServerClosedConnection", urlError(io.EOF), true},
		{"ServerClosedMidResponse", urlError(io.ErrUnexpectedEOF), true},
		{"UnsupportedScheme", urlError(errors.New(`unsupported protocol scheme "ftp"`)),
			false},
		{"CertificateUntrusted", urlError(&tls.CertificateVerificationError{
			Err: x509.UnknownAuthorityError{}}), false},
		{"RedirectPolicy", urlError(errors.New("stopped after 10 redirects")), false},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			assert.Equal(t, tc.want, IsRetryableError(tc.err))
		})
	}
}
