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
	"net/url"
	"regexp"
	"strings"

	log "github.com/sirupsen/logrus"
	"github.com/ukama/ukama/systems/common/ukama"
	pb "github.com/ukama/ukama/systems/node/software/pb/gen"
	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
	"gorm.io/gorm/clause"
)

var token = regexp.MustCompile(`^[a-zA-Z0-9_+][a-zA-Z0-9_.+-]{0,126}$`)
var digest = regexp.MustCompile(`^[a-f0-9]{64}$`)

type recoveryReport struct {
	Board        string        `json:"board"`
	Mode         string        `json:"mode"`
	Reason       string        `json:"reason"`
	Release      string        `json:"release"`
	LastRepairId *int64        `json:"lastRepairId"`
	Result       *repairResult `json:"result,omitempty"`
}

type repairResult struct {
	RepairId int64  `json:"repairId"`
	Phase    string `json:"phase"`
	Reason   string `json:"reason,omitempty"`
}

// The node and board are already identified by the check-in. App repairs
// default to the current release and a unique space in the manifest.
type repairRequest struct {
	RepairId int64  `json:"repairId"`
	Kind     string `json:"kind"`
	App      string `json:"app,omitempty"`
	Space    string `json:"space,omitempty"`
	Tag      string `json:"tag,omitempty"`
	Release  string `json:"release,omitempty"`
	URL      string `json:"url"`
	SHA256   string `json:"sha256"`
	Size     int64  `json:"size"`
}

func boardOf(node string) string {
	id, err := ukama.ValidateNodeId(node)
	if err != nil || node != id.String() {
		return ""
	}
	switch id.GetNodeType() {
	case ukama.NODE_ID_TYPE_TOWERNODE, ukama.NODE_ID_TYPE_HOMENODE:
		return "com"
	case ukama.NODE_ID_TYPE_AMPNODE:
		return "anode"
	case ukama.NODE_ID_TYPE_CNODE:
		return "cnode"
	}
	return ""
}

func exactTag(tag string) bool {
	return token.MatchString(tag) && !strings.EqualFold(tag, "latest") &&
		!strings.EqualFold(tag, "current")
}

func (job *repairRequest) valid(report *recoveryReport) bool {
	if report == nil || report.LastRepairId == nil ||
		job.RepairId <= *report.LastRepairId || job.Size < 1 ||
		!digest.MatchString(job.SHA256) || len(job.URL) > 2048 {
		return false
	}
	u, err := url.Parse(job.URL)
	if err != nil || u.Scheme != "http" || u.Hostname() == "" ||
		u.User != nil || len(u.Path) < 2 ||
		strings.ContainsAny(job.URL, " \t\r\n#\\") {
		return false
	}
	switch job.Kind {
	case "image":
		return token.MatchString(job.Release) && job.App == "" &&
			job.Space == "" && job.Tag == ""
	case "app":
		return job.Size <= 512<<20 && token.MatchString(job.App) &&
			exactTag(job.Tag) && (job.Release == "" ||
			job.Release == report.Release) &&
			(job.Space == "" || token.MatchString(job.Space))
	}
	return false
}

// Store receipts independently of the future repair scheduler. A lost
// response may deliver the same result again after a reboot.
func (s *SoftwareServer) saveReceipt(ctx context.Context, node, board string,
	result *repairResult) error {

	var saved db.RepairReceipt

	if result.RepairId <= 0 || len(result.Reason) > 128 {
		return errInvalid
	}
	switch result.Phase {
	case "confirmed", "trial-failed", "failed", "artifact-unavailable":
	default:
		return errInvalid
	}
	row := db.RepairReceipt{
		NodeId: node, Board: board, RepairId: result.RepairId,
		Phase: result.Phase, Reason: result.Reason,
	}
	store := s.managed.WithContext(ctx)
	created := store.Clauses(clause.OnConflict{DoNothing: true}).Create(&row)
	if created.Error != nil || created.RowsAffected == 1 {
		return created.Error
	}
	err := store.Where("node_id = ? AND board = ?", node, board).
		Where("repair_id = ? AND phase = ?", row.RepairId, row.Phase).
		Take(&saved).Error
	if err != nil {
		return err
	}
	if saved.Reason != row.Reason && row.Phase != "confirmed" {
		return errConflict
	}
	return nil
}

// Repair selection is intentionally deferred. No job means stay on B.
func (s *SoftwareServer) nextRepair(ctx context.Context, node string,
	report *recoveryReport) (*repairRequest, error) {
	return nil, nil
}

func (s *SoftwareServer) Recovery(ctx context.Context,
	req *pb.ReportRequest) (*pb.ReportResponse, error) {

	var report recoveryReport
	node := req.GetNodeId()
	data := req.GetPayload()
	if len(data) > 8192 || decode(data, &report) != nil ||
		report.Board == "" || boardOf(node) != report.Board ||
		report.Mode != "recovery" || report.LastRepairId == nil ||
		*report.LastRepairId < 0 || !token.MatchString(report.Release) ||
		report.Reason == "" || len(report.Reason) > 128 {
		return nil, status.Error(codes.InvalidArgument, "invalid check-in")
	}

	if report.Result != nil {
		// Only a previously armed trial can be confirmed or fail on boot.
		phase := report.Result.Phase
		if (phase == "confirmed" || phase == "trial-failed") &&
			report.Result.RepairId > *report.LastRepairId {
			return nil, status.Error(codes.InvalidArgument, "unarmed trial")
		}
		err := s.saveReceipt(ctx, node, report.Board, report.Result)
		if err == errInvalid || err == errConflict {
			return nil, status.Error(codes.InvalidArgument, "invalid receipt")
		}
		if err != nil {
			return nil, status.Error(codes.Unavailable, "receipt not stored")
		}
		return acknowledge(reportAck{
			RepairId: report.Result.RepairId, Phase: report.Result.Phase,
		})
	}

	// Close the production operation if the node has fallen back to B.
	if err := s.inRecovery(node); err != nil {
		return nil, status.Error(codes.Unavailable, "update state unavailable")
	}
	log.Debugf("recovery node=%s board=%s release=%s last=%d", node,
		report.Board, report.Release, *report.LastRepairId)
	job, err := s.nextRepair(ctx, node, &report)
	if err != nil {
		return nil, err
	}
	if job == nil {
		return reply(struct{}{})
	}
	if !job.valid(&report) {
		return nil, status.Error(codes.Internal, "invalid repair job")
	}
	return reply(job)
}
