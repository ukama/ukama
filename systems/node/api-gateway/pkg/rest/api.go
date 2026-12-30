/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */

package rest

type PingNodeRequest struct {
	NodeId string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
}

type RestartNodeRequest struct {
	NodeId string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
}

type ConfigNodeRequest struct {
	NodeId    string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
	RequestId string `json:"request_id" validate:"required"`
	SiteId    string `json:"site_id" validate:"required"`
	NetworkId string `json:"network_id" validate:"required"`
}

type DeleteNodeConfigRequest struct {
	NodeId    string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
	RequestId string `json:"request_id" validate:"required"`
	SiteId    string `json:"site_id" validate:"required"`
	NetworkId string `json:"network_id" validate:"required"`
}

type ToggleSwitchPortRequest struct {
	NodeId string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
	Status bool   `json:"status"`
	Port   int32  `json:"port" validate:"required"`
}

type ToggleStateRequest struct {
	NodeId string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
	State  string `json:"state" path:"state" validate:"required,oneof=on off"`
}
type GetStatesRequest struct {
	NodeId string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
}

type GetLatestStateRequest struct {
	NodeId    string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
	RequestId string `json:"request_id" query:"request_id"`
}

type GetStatesHistoryRequest struct {
	NodeId     string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
	PageNumber int32  `json:"page_number" query:"page_number"`
	PageSize   int32  `json:"page_size" query:"page_size"`
	StartTime  string `json:"start_time" query:"start_time"`
	EndTime    string `json:"end_time" query:"end_time"`
}
type EnforceStateTransitionRequest struct {
	NodeId string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
	Event  string `json:"event" validate:"required" example:"{{Event}}" path:"event"`
}
type ApplyConfigRequest struct {
	Commit string `json:"commit" path:"commit" example:"commit" validate:"required"`
}

type GetConfigVersionRequest struct {
	NodeId string `json:"node_id" path:"node_id" validate:"required"`
}

type UpdateSoftwareRequest struct {
	Name   string `json:"name" validate:"required" path:"name"`
	Tag    string `json:"tag" validate:"required" path:"tag"`
	NodeId string `json:"node_id" validate:"required" path:"node_id"`
}

type ListAppsRequest struct{}

type PromoteReleaseRequest struct {
	Name    string `json:"name" validate:"required" path:"name"`
	Version string `json:"version" validate:"required" path:"version"`
	Type    string `json:"type" query:"type"`
}

type GetReleaseCatalogRequest struct {
	Name string `json:"name" query:"name"`
	Type string `json:"type" query:"type"`
}

type ListSoftwareRequest struct {
	NodeId  string `json:"node_id" form:"node_id" query:"node_id"`
	AppName string `json:"app_name" form:"app_name" query:"app_name"`
	Status  string `json:"status" form:"status" query:"status" binding:"required" validate:"eq=unknown|eq=update_available|eq=up_to_date|eq=update_in_progress|eq=update_failed"`
}
type SiteActionRequest struct {
	SiteId      string `json:"site_id" validate:"required" path:"site_id"`
	Reason      string `json:"reason"`
	RequestedBy string `json:"requestedBy"`
	State       string `json:"state" path:"state" validate:"required,oneof=on off"`
}

type SiteToggleActionRequest struct {
	SiteId string `json:"site_id" validate:"required" path:"site_id"`
	State  string `json:"state" path:"state" validate:"required,oneof=on off"`
}

type SiteStateRequest struct {
	SiteId string `json:"site_id" validate:"required" path:"site_id"`
}

type SitePortMapRequest struct {
	SiteId  string             `json:"site_id" validate:"required" path:"site_id"`
	CNodeId string             `json:"cnode_id"`
	Ports   []SitePortMapEntry `json:"ports" validate:"required"`
}

type SitePortMapEntry struct {
	Port    int32  `json:"port" validate:"required"`
	Role    string `json:"role" validate:"required"`
	NodeId  string `json:"node_id"`
	Class   string `json:"class" validate:"required"`
	Policy  string `json:"policy" validate:"required"`
	CnodeId string `json:"cnode_id"`
}

type PowerCycleNodeRequest struct {
	SiteId      string `json:"site_id" validate:"required" path:"site_id"`
	Role        string `json:"role" validate:"required" path:"role"`
	Reason      string `json:"reason"`
	RequestedBy string `json:"requestedBy"`
}

type GetNodeHealthReportsRequest struct {
	NodeId     string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
	ReportId   string `json:"reportId" form:"reportId" query:"reportId"`
	ReportedAt int64  `json:"reportedAt" form:"reportedAt" query:"reportedAt" description:"Unix seconds"`
	Timeframe  string `json:"timeframe" form:"timeframe" query:"timeframe" default:"all" validate:"oneof=all latest"`
}

type GetNodeAppsRequest struct {
	NodeId   string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
	ReportId string `json:"reportId" form:"reportId" query:"reportId"`
	AppName  string `json:"appName" form:"appName" query:"appName"`
}

type GetNodeInterfacesRequest struct {
	NodeId   string `json:"node_id" validate:"required" example:"{{NodeId}}" path:"node_id"`
	ReportId string `json:"reportId" form:"reportId" query:"reportId"`
}

type ToggleInternetSwitchRequest struct {
	SiteId string `json:"site_id" validate:"required" path:"site_id"`
	Status bool   `json:"status"`
	Port   int32  `json:"port" validate:"required"`
}

type SetUpdateWindowRequest struct {
	NetworkId       string   `json:"network_id" validate:"required" path:"network_id"`
	Enabled         *bool    `json:"enabled" validate:"required"`
	Days            []string `json:"days" validate:"dive,oneof=SUNDAY MONDAY TUESDAY WEDNESDAY THURSDAY FRIDAY SATURDAY"`
	StartTime       string   `json:"start_time" validate:"required"`
	DurationMinutes uint32   `json:"duration_minutes" validate:"required"`
	Timezone        string   `json:"timezone"`
}

type NetworkUpdateRequest struct {
	NetworkId string `json:"network_id" validate:"required" path:"network_id"`
}
