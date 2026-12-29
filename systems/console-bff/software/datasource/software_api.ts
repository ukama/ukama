/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */
import { VERSION } from "../../common/configs";
import { BaseRESTDataSource } from "../../common/datasource";
import {
  GetReleaseCatalogInput,
  GetSoftwaresInput,
  PromoteReleaseInputDto,
  PromoteReleaseResponse,
  ReleaseCatalog,
  SetUpdateWindowInput,
  Softwares,
  StringResponse,
  UpdateRun,
  UpdateSoftwareInputDto,
  UpdateWindow,
} from "../resolvers/types";
import {
  isNotFound,
  mapPromoteRelease,
  mapReleaseCatalog,
  mapSoftwares,
  mapUpdateRun,
  mapUpdateSoftware,
  mapUpdateWindow,
} from "./mapper";

const SOFTWARE = "software";
const UPDATES = "updates";

class SoftwareAPI extends BaseRESTDataSource {
  getSoftwares = async (
    baseURL: string,
    data: GetSoftwaresInput
  ): Promise<Softwares> => {
    const { name, nodeId, status } = data;
    const queryParams = new URLSearchParams();
    if (name) {
      queryParams.append("name", name);
    }
    if (nodeId) {
      queryParams.append("node_id", nodeId);
    }
    if (status) {
      queryParams.append("status", status);
    }
    this.logger.debug(
      `GetSoftwares [GET]: ${baseURL}/${VERSION}/${SOFTWARE}?${queryParams.toString()}`
    );
    this.baseURL = baseURL;
    return this.get(`/${VERSION}/${SOFTWARE}?${queryParams.toString()}`)
      .then(softwares => {
        return mapSoftwares(softwares);
      })
      .catch(error => {
        this.logger.error(`Error getting softwares: ${error}`);
        throw error;
      });
  };

  updateSoftware = async (
    baseURL: string,
    data: UpdateSoftwareInputDto
  ): Promise<StringResponse> => {
    const { name, nodeId, tag } = data;
    this.logger.debug(
      `UpdateSoftware [POST]: ${baseURL}/${VERSION}/${SOFTWARE}/update/${data.name}/${data.tag}/${data.nodeId}`
    );
    this.baseURL = baseURL;
    return this.post(`/${VERSION}/${SOFTWARE}/update/${name}/${tag}/${nodeId}`)
      .then(apps => {
        return mapUpdateSoftware(apps);
      })
      .catch(error => {
        this.logger.error(`Error getting apps: ${error}`);
        throw error;
      });
  };

  promoteRelease = async (
    baseURL: string,
    data: PromoteReleaseInputDto
  ): Promise<PromoteReleaseResponse> => {
    const { name, version, type } = data;
    const query = type ? `?type=${encodeURIComponent(type)}` : "";
    this.logger.debug(
      `PromoteRelease [POST]: ${baseURL}/${VERSION}/${SOFTWARE}/promote/${name}/${version}${query}`
    );
    this.baseURL = baseURL;
    return this.post(
      `/${VERSION}/${SOFTWARE}/promote/${name}/${version}${query}`
    )
      .then(res => {
        return mapPromoteRelease(res);
      })
      .catch(error => {
        this.logger.error(`Error promoting release: ${error}`);
        throw error;
      });
  };

  getReleaseCatalog = async (
    baseURL: string,
    data: GetReleaseCatalogInput
  ): Promise<ReleaseCatalog> => {
    const queryParams = new URLSearchParams();
    if (data.name) {
      queryParams.append("name", data.name);
    }
    if (data.type) {
      queryParams.append("type", data.type);
    }
    const qs = queryParams.toString();
    this.logger.debug(
      `GetReleaseCatalog [GET]: ${baseURL}/${VERSION}/${SOFTWARE}/releases${
        qs ? `?${qs}` : ""
      }`
    );
    this.baseURL = baseURL;
    return this.get(`/${VERSION}/${SOFTWARE}/releases${qs ? `?${qs}` : ""}`)
      .then(res => {
        return mapReleaseCatalog(res);
      })
      .catch(error => {
        this.logger.error(`Error getting release catalog: ${error}`);
        throw error;
      });
  };

  getUpdateWindow = async (
    baseURL: string,
    networkId: string
  ): Promise<UpdateWindow | null> => {
    this.logger.debug(
      `GetUpdateWindow [GET]: ${baseURL}/${VERSION}/${UPDATES}/windows/${networkId}`
    );
    this.baseURL = baseURL;
    return this.get(`/${VERSION}/${UPDATES}/windows/${networkId}`)
      .then(res => {
        return mapUpdateWindow(res);
      })
      .catch(error => {
        if (isNotFound(error)) {
          return null;
        }
        this.logger.error(`Error getting update window: ${error}`);
        throw error;
      });
  };

  setUpdateWindow = async (
    baseURL: string,
    data: SetUpdateWindowInput
  ): Promise<UpdateWindow> => {
    const { networkId, enabled, days, startTime, durationMinutes, timezone } =
      data;
    this.logger.debug(
      `SetUpdateWindow [PUT]: ${baseURL}/${VERSION}/${UPDATES}/windows/${networkId}`
    );
    this.baseURL = baseURL;
    return this.put(`/${VERSION}/${UPDATES}/windows/${networkId}`, {
      body: {
        enabled,
        days,
        start_time: startTime,
        duration_minutes: durationMinutes,
        timezone: timezone ?? "",
      },
    })
      .then(res => {
        return mapUpdateWindow(res);
      })
      .catch(error => {
        this.logger.error(`Error setting update window: ${error}`);
        throw error;
      });
  };

  getLatestUpdateRun = async (
    baseURL: string,
    networkId: string
  ): Promise<UpdateRun | null> => {
    this.logger.debug(
      `GetLatestUpdateRun [GET]: ${baseURL}/${VERSION}/${UPDATES}/runs/${networkId}`
    );
    this.baseURL = baseURL;
    return this.get(`/${VERSION}/${UPDATES}/runs/${networkId}`)
      .then(res => {
        return mapUpdateRun(res);
      })
      .catch(error => {
        if (isNotFound(error)) {
          return null;
        }
        this.logger.error(`Error getting latest update run: ${error}`);
        throw error;
      });
  };
}

export default SoftwareAPI;
