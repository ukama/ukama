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
	"fmt"
	"strings"
	"time"

	log "github.com/sirupsen/logrus"
	evt "github.com/ukama/ukama/systems/common/events"
	"github.com/ukama/ukama/systems/common/msgbus"
	cpb "github.com/ukama/ukama/systems/common/pb/events"
	epb "github.com/ukama/ukama/systems/common/pb/gen/events"
	"github.com/ukama/ukama/systems/common/ukama"
	"github.com/ukama/ukama/systems/common/uuid"
	"github.com/ukama/ukama/systems/common/validation"
	hpb "github.com/ukama/ukama/systems/node/health/pb/gen"
	"github.com/ukama/ukama/systems/node/software/pkg"
	"github.com/ukama/ukama/systems/node/software/pkg/db"
	"google.golang.org/grpc/codes"
	"google.golang.org/grpc/status"
)

const logMsgRoutingKey = "Received a message with Routing key %s and Message %+v"
const errFailedUpdateSoftware = "failed to update software: %w"

type SoftwareUpdateEventServer struct {
	s       *SoftwareServer
	orgName string
	epb.UnimplementedEventNotificationServiceServer
}

func NewSoftwareEventServer(orgName string,
	s *SoftwareServer) *SoftwareUpdateEventServer {
	return &SoftwareUpdateEventServer{
		s:       s,
		orgName: orgName,
	}
}
func (n *SoftwareUpdateEventServer) EventNotification(ctx context.Context,
	e *epb.Event) (*epb.EventResponse, error) {
	log.Infof(logMsgRoutingKey, e.RoutingKey, e.Msg)
	switch e.RoutingKey {
	case pkg.FeederResultRoute(n.orgName):
		return n.handleDeliveryResult(e)
	case msgbus.PrepareRoute(n.orgName,
		"event.cloud.global.{{ .Org}}.hub.artifactmanager.app.uploaded"):
		return n.handleArtifactUploadedEvent(ctx, e)
	case msgbus.PrepareRoute(n.orgName,
		"event.cloud.global.{{ .Org}}.hub.distributor.app.chunkready"):
		return n.handleNodeAppChunkReadyEvent(ctx, e)
	case msgbus.PrepareRoute(n.orgName,
		evt.NodeStateEventRoutingKey[evt.NodeStateEventOnline]):
		return n.handleNodeOnlineEvent(ctx, e)
	case msgbus.PrepareRoute(n.orgName,
		evt.NodeStateEventRoutingKey[evt.NodeStateEventDelete]):
		return n.handleNodeDeleteEvent(ctx, e)
	case msgbus.PrepareRoute(n.orgName,
		"event.cloud.local.{{ .Org}}.node.health.apps.changed"):
		return n.handleHealthAppsChangedEvent(ctx, e)

	default:
		log.Errorf("No handler routing key %s", e.RoutingKey)
	}

	return &epb.EventResponse{}, nil
}

// objectTypeFromRoutingKey extracts the artifact type from
// ...hub.<service>.<object>.<action>.
func objectTypeFromRoutingKey(rk string) string {
	parts := strings.Split(rk, ".")
	if len(parts) >= 2 {
		return parts[len(parts)-2]
	}
	return "app"
}

func (n *SoftwareUpdateEventServer) handleNodeOnlineEvent(ctx context.Context,
	e *epb.Event) (*epb.EventResponse, error) {
	msg, err := cpb.UnmarshalProtoEvent[epb.NodeOnlineEvent](e.Msg)
	if err != nil {
		return nil, fmt.Errorf("failed to unmarshal node online event: %w", err)
	}

	nodeType := ukama.GetNodeType(msg.NodeId)
	if nodeType == nil {
		return nil, fmt.Errorf("failed to get node type for node %s: %w", msg.NodeId, err)
	}

	err = n.s.nodeRepo.Create(db.Node{
		NodeId:   msg.NodeId,
		NodeType: ukama.NodeType(*nodeType),
	})
	if err != nil {
		if !strings.Contains(strings.ToLower(err.Error()), "duplicate") {
			return nil, fmt.Errorf("failed to create node %s: %w", msg.NodeId, err)
		}
		log.Infof("Node %s already exists, reusing existing record", msg.NodeId)
	}

	// Health-driven reconcile of installed apps/versions. Safe when health isn't ready
	// yet (returns empty); the periodic reconcile and watchers converge later.
	if err := n.reconcileApps(msg.NodeId); err != nil {
		log.Errorf("failed to reconcile apps for node %s: %v", msg.NodeId, err)
	}
	if err := n.reconcileSoftware(msg.NodeId); err != nil {
		log.Errorf("failed to reconcile software for node %s: %v", msg.NodeId, err)
	}

	// Catalog-driven: a newly-onboarded node immediately learns of available updates
	// from the persistent desired-release store — the fix for the availability/timing break.
	if err := n.applyDesiredToNode(msg.NodeId); err != nil {
		log.Errorf("failed to apply desired to node %s: %v", msg.NodeId, err)
	}

	return &epb.EventResponse{}, nil
}

func (n *SoftwareUpdateEventServer) handleNodeDeleteEvent(ctx context.Context,
	e *epb.Event) (*epb.EventResponse, error) {
	msg, err := cpb.UnmarshalProtoEvent[epb.EventRegistryNodeDelete](e.Msg)
	if err != nil {
		return nil, fmt.Errorf("failed to unmarshal node delete event: %w", err)
	}

	if err := n.s.nodeRepo.Delete(msg.NodeId); err != nil {
		return nil, fmt.Errorf("failed to delete node %s: %w", msg.NodeId, err)
	}
	log.Infof("Deleted node %s and its software records", msg.NodeId)

	return &epb.EventResponse{}, nil
}

// handleHealthAppsChangedEvent reconciles a single node's installed apps/software
// from health and applies the desired release. Driven by the health service's
// change-only notification, so software need not listen to the periodic health
// report firehose.
func (n *SoftwareUpdateEventServer) handleHealthAppsChangedEvent(ctx context.Context,
	e *epb.Event) (*epb.EventResponse, error) {
	p, err := cpb.UnmarshalProtoEvent[epb.HealthAppsChangedEvent](e.Msg)
	if err != nil {
		return nil, fmt.Errorf("failed to unmarshal health apps changed event: %w", err)
	}
	log.Infof("health apps changed for node %s; reconciling", p.NodeId)
	if err := n.reconcileApps(p.NodeId); err != nil {
		log.Errorf("apps-changed: reconcile apps for %s: %v", p.NodeId, err)
	}
	if err := n.reconcileSoftware(p.NodeId); err != nil {
		log.Errorf("apps-changed: reconcile software for %s: %v", p.NodeId, err)
	}
	if err := n.applyDesiredToNode(p.NodeId); err != nil {
		log.Errorf("apps-changed: apply desired for %s: %v", p.NodeId, err)
	}
	return &epb.EventResponse{}, nil
}

func isUpdateOutcomeOwned(status ukama.SoftwareStatusType) bool {
	return status == ukama.SoftwareStatusType(ukama.UpdateInProgress) ||
		status == ukama.SoftwareStatusType(ukama.UpdateFailed)
}

// applyDesiredToNode sets each of the node's software rows to the fleet-wide desired
// version (from the catalog) and flags UpdateAvailable where the node lags.
func (n *SoftwareUpdateEventServer) applyDesiredToNode(nodeID string) error {
	rows, err := n.s.sRepo.List(nodeID, ukama.Unknown, "")
	if err != nil {
		return err
	}
	for _, sw := range rows {
		d, err := n.s.releaseRepo.GetDesired(sw.AppName, "app")
		if err != nil || d == nil {
			continue
		}
		if isUpdateOutcomeOwned(sw.Status) {
			log.Infof("applyDesiredToNode: leaving %s app=%s in %s", sw.Id, sw.AppName, sw.Status)

			continue
		}
		sw.DesiredVersion = d.DesiredVersion
		diff := validation.IsVersionMismatch(sw.CurrentVersion, d.DesiredVersion)
		if n.s.managed != nil {
			diff = packageTag(sw.CurrentVersion) != packageTag(sw.DesiredVersion)
		}
		if diff {
			sw.Status = ukama.SoftwareStatusType(ukama.UpdateAvailable)
		} else {
			sw.Status = ukama.SoftwareStatusType(ukama.UpToDate)
		}
		if n.s.managed != nil {
			err = n.s.managed.Model(&db.Software{}).
				Where("id = ? AND updated_at = ?", sw.Id, sw.UpdatedAt).
				Select("desired_version", "status").Updates(sw).Error
		} else {
			err = n.s.sRepo.Update(sw)
		}
		if err != nil {
			log.Errorf("applyDesiredToNode: update %s: %v", sw.Id, err)
		}
	}
	return nil
}

// handleArtifactUploadedEvent records availability only — it does NOT set desired
// or touch any node's status. Promotion is an explicit, separate action.
func (n *SoftwareUpdateEventServer) handleArtifactUploadedEvent(ctx context.Context,
	e *epb.Event) (*epb.EventResponse, error) {
	p, err := cpb.UnmarshalProtoEvent[epb.EventArtifactUploaded](e.Msg)
	if err != nil {
		return nil, fmt.Errorf("failed to unmarshal artifact uploaded event: %w", err)
	}
	aType := objectTypeFromRoutingKey(e.RoutingKey)
	if err := n.s.releaseRepo.Upsert(&db.ReleaseCatalog{
		Name: p.Name, Type: aType, Version: p.Version, Available: true, UploadedAt: time.Now(),
	}); err != nil {
		return nil, fmt.Errorf("failed to upsert release catalog: %w", err)
	}
	log.Infof("catalog: %s/%s@%s recorded available", aType, p.Name, p.Version)
	return &epb.EventResponse{}, nil
}

// handleNodeAppChunkReadyEvent only flags the catalog row as chunked — it no longer
// drives any node's desired version.
func (n *SoftwareUpdateEventServer) handleNodeAppChunkReadyEvent(ctx context.Context,
	e *epb.Event) (*epb.EventResponse, error) {
	p, err := cpb.UnmarshalProtoEvent[epb.EventArtifactChunkReady](e.Msg)
	if err != nil {
		return nil, fmt.Errorf("failed to unmarshal node app chunk ready event: %w", err)
	}
	aType := objectTypeFromRoutingKey(e.RoutingKey)
	// chunkready can arrive before uploaded — ensure the row exists, then flag it.
	if err := n.s.releaseRepo.Upsert(&db.ReleaseCatalog{Name: p.Name, Type: aType,
		Version: p.Version, Available: true}); err != nil {
		return nil, fmt.Errorf("failed to upsert release catalog: %w", err)
	}
	if err := n.s.releaseRepo.SetChunked(p.Name, aType, p.Version); err != nil {
		return nil, fmt.Errorf("failed to mark chunked: %w", err)
	}
	log.Infof("catalog: %s/%s@%s chunk index ready", aType, p.Name, p.Version)
	return &epb.EventResponse{}, nil
}

func (n *SoftwareUpdateEventServer) reconcileSoftware(nodeID string) error {
	log.Infof("Reconciling software for node %s", nodeID)
	hrApps, err := n.listApps(nodeID)
	if err != nil {
		return fmt.Errorf("failed to get apps for node %s: %w", nodeID, err)
	}
	if len(hrApps.Apps) == 0 {
		log.Infof("No apps found for node %s", nodeID)
		return nil
	}

	for _, capp := range hrApps.Apps {
		listSoftware, err := n.s.sRepo.List(nodeID, ukama.Unknown, capp.Name)
		if err != nil {
			return fmt.Errorf("failed to list software for node %s: %w", nodeID, err)
		}

		if len(listSoftware) == 0 {
			err := n.s.sRepo.Create(&db.Software{
				Id:             uuid.NewV4(),
				NodeId:         nodeID,
				AppName:        capp.Name,
				CurrentVersion: capp.Version,
				DesiredVersion: "",
				ReleaseDate:    time.Now(),
				Status:         ukama.UpToDate,
				ChangeLogs:     []string{},
			})
			if err != nil {
				return fmt.Errorf("failed to create software: %w", err)
			}

		} else if n.s.managed != nil {
			// Health can observe trial binaries. Never take ownership
			// of a managed operation or replace a newer database row.
			sw := listSoftware[0]
			if isUpdateOutcomeOwned(sw.Status) ||
				packageTag(sw.CurrentVersion) == packageTag(capp.Version) {
				continue
			}
			err = n.s.managed.Model(&db.Software{}).
				Where("id = ? AND updated_at = ?", sw.Id, sw.UpdatedAt).
				Update("current_version", capp.Version).Error
			if err != nil {
				return fmt.Errorf(errFailedUpdateSoftware, err)
			}
		} else {
			err := n.s.sRepo.Update(&db.Software{
				Id:             listSoftware[0].Id,
				NodeId:         nodeID,
				AppName:        capp.Name,
				CurrentVersion: capp.Version,
				DesiredVersion: listSoftware[0].DesiredVersion,
				ReleaseDate:    listSoftware[0].ReleaseDate,
				Status:         listSoftware[0].Status,
				ChangeLogs:     listSoftware[0].ChangeLogs,
			})
			if err != nil {
				return fmt.Errorf(errFailedUpdateSoftware, err)
			}
		}
	}
	log.Infof("Reconciled software for node %s", nodeID)
	return nil
}

func (n *SoftwareUpdateEventServer) reconcileApps(nodeID string) error {
	log.Infof("Reconciling apps for node %s", nodeID)

	nID, nodeType, err := ukama.ValidateNodeIdAndType(nodeID)
	if err != nil {
		return err
	}

	hrApps, err := n.listApps(nodeID)
	if err != nil {
		return fmt.Errorf("failed to list apps: %w", err)
	}

	if len(hrApps.Apps) == 0 {
		log.Infof("No apps found from health for node %s", nID.String())
		return nil
	}

	apps, err := n.s.appRepo.GetAll()
	if err != nil {
		return fmt.Errorf("failed to get apps: %w", err)
	}

	missingApps := findMissingApps(hrApps.Apps, apps, nodeType)
	if err := n.createMissingApps(missingApps); err != nil {
		return err
	}

	return nil
}

func findMissingApps(hrApps []*hpb.App, apps []db.App,
	nodeType *string) map[string]db.App {
	appNames := make(map[string]struct{}, len(apps))
	for _, app := range apps {
		appNames[strings.ToLower(app.Name)] = struct{}{}
	}

	missingByName := make(map[string]db.App)
	for _, capp := range hrApps {
		name := strings.TrimSpace(capp.Name)
		if name == "" {
			continue
		}

		lowerName := strings.ToLower(name)
		if _, found := appNames[lowerName]; found {
			continue
		}
		if _, exists := missingByName[lowerName]; exists {
			continue
		}
		uid := uuid.NewV4()
		missingByName[lowerName] = db.App{
			Id:          uid,
			Name:        name,
			Space:       "system",
			MetricsKeys: []string{name + "_cpu", name + "_memory", name + "_disk"},
			Notes:       "App is installed on " + ukama.GetPlaceholderNameByType(*nodeType),
		}
	}

	return missingByName
}

func (n *SoftwareUpdateEventServer) createMissingApps(
	missingApps map[string]db.App) error {
	for _, app := range missingApps {
		if err := n.s.appRepo.Create(app); err != nil {
			if strings.Contains(strings.ToLower(err.Error()), "duplicate") {
				continue
			}
			return fmt.Errorf("failed to create app: %w", err)
		}
	}
	return nil
}

func (n *SoftwareUpdateEventServer) listApps(nodeId string) (*hpb.ListAppsResponse,
	error) {
	healthClient, err := n.s.healthClient.GetClient()
	if err != nil {
		return nil, fmt.Errorf("failed to get health client: %w", err)
	}
	response, err := healthClient.ListApps(context.Background(), &hpb.ListAppsRequest{
		NodeId: nodeId,
	})
	if err != nil {
		return nil, fmt.Errorf("failed to get apps: %w", err)
	}
	return response, nil
}

// Delivery only confirms that Starter received the request. Lookout reports
// the final application outcome, which can still be a rollback.
func (n *SoftwareUpdateEventServer) handleDeliveryResult(e *epb.Event) (*epb.EventResponse, error) {
	msg, err := cpb.UnmarshalProtoEvent[epb.NodeFeederRequestResult](e.Msg)
	if err != nil {
		return nil, err
	}
	if n.s.managed == nil || msg.Path != starterUpdatePath || msg.HttpMethod != "POST" ||
		msg.OperationId == "" || msg.FencingToken == 0 || msg.NodeId == "" {
		return &epb.EventResponse{}, nil
	}
	switch msg.Outcome {
	case epb.NodeFeederRequestResult_DELIVERED:
		if err := n.s.markDelivered(msg.NodeId, msg.OperationId, msg.FencingToken); err != nil {
			return nil, status.Errorf(codes.Unavailable, "record delivery: %v", err)
		}
	case epb.NodeFeederRequestResult_REJECTED, epb.NodeFeederRequestResult_DROPPED:
		reason := fmt.Sprintf("Node Feeder %s (HTTP %d): %.128s",
			msg.Outcome, msg.HttpStatus, msg.Reason)
		if err := n.s.deliveryFailed(msg.NodeId, msg.OperationId, msg.FencingToken,
			reason); err != nil {
			return nil, status.Errorf(codes.Unavailable, "record delivery failure: %v", err)
		}
	}
	return &epb.EventResponse{}, nil
}
