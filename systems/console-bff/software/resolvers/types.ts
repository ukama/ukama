/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2023-present, Ukama Inc.
 */
import { Field, InputType, Int, ObjectType } from "type-graphql";

import {
  SOFTWARE_STATUS,
  UPDATE_RUN_STATUS,
  UPDATE_WEEKDAY,
} from "../../common/enums";

@InputType()
export class GetSoftwaresInput {
  @Field()
  name: string;

  @Field()
  nodeId: string;

  @Field(() => SOFTWARE_STATUS)
  status: SOFTWARE_STATUS;
}

@ObjectType()
export class Softwares {
  @Field(() => [Software])
  software: Software[];
}

@ObjectType()
export class Software {
  @Field()
  id: string;

  @Field()
  releaseDate: string;

  @Field()
  nodeId: string;

  @Field(() => SOFTWARE_STATUS)
  status: SOFTWARE_STATUS;

  @Field(() => [String])
  changeLog: string[];

  @Field()
  currentVersion: string;

  @Field()
  desiredVersion: string;

  @Field()
  name: string;

  @Field()
  space: string;

  @Field()
  notes: string;

  @Field(() => [String])
  metricsKeys: string[];

  @Field()
  createdAt: string;

  @Field()
  updatedAt: string;
}

@InputType()
export class UpdateSoftwareInputDto {
  @Field()
  name: string;

  @Field()
  nodeId: string;

  @Field()
  tag: string;
}

@ObjectType()
export class StringResponse {
  @Field()
  message: string;
}

@InputType()
export class PromoteReleaseInputDto {
  @Field()
  name: string;

  @Field()
  version: string;

  @Field({ nullable: true })
  type?: string;
}

@ObjectType()
export class PromoteReleaseResponse {
  @Field()
  message: string;

  @Field()
  name: string;

  @Field()
  desiredVersion: string;
}

@InputType()
export class GetReleaseCatalogInput {
  @Field({ nullable: true })
  name?: string;

  @Field({ nullable: true })
  type?: string;
}

@ObjectType()
export class Release {
  @Field()
  name: string;

  @Field()
  type: string;

  @Field()
  version: string;

  @Field()
  available: boolean;

  @Field()
  chunked: boolean;

  @Field()
  desired: boolean;

  @Field()
  uploadedAt: string;
}

@ObjectType()
export class ReleaseCatalog {
  @Field(() => [Release])
  releases: Release[];
}

@ObjectType()
export class UpdateWindow {
  @Field()
  networkId: string;

  @Field()
  enabled: boolean;

  @Field(() => [UPDATE_WEEKDAY])
  days: UPDATE_WEEKDAY[];

  @Field()
  startTime: string;

  @Field(() => Int)
  durationMinutes: number;

  @Field()
  timezone: string;

  @Field()
  updatedAt: string;
}

@InputType()
export class SetUpdateWindowInput {
  @Field()
  networkId: string;

  @Field()
  enabled: boolean;

  @Field(() => [UPDATE_WEEKDAY])
  days: UPDATE_WEEKDAY[];

  @Field()
  startTime: string;

  @Field(() => Int)
  durationMinutes: number;

  @Field({ nullable: true })
  timezone?: string;
}

@ObjectType()
export class UpdateRunApp {
  @Field()
  name: string;

  @Field(() => Int)
  pending: number;

  @Field(() => Int)
  sent: number;

  @Field(() => Int)
  inProgress: number;

  @Field(() => Int)
  done: number;

  @Field(() => Int)
  failed: number;
}

@ObjectType()
export class UpdateRun {
  @Field()
  id: string;

  @Field()
  networkId: string;

  @Field(() => UPDATE_RUN_STATUS)
  status: UPDATE_RUN_STATUS;

  @Field()
  windowStart: string;

  @Field()
  windowEnd: string;

  @Field()
  createdAt: string;

  @Field()
  updatedAt: string;

  @Field(() => [UpdateRunApp])
  apps: UpdateRunApp[];
}
