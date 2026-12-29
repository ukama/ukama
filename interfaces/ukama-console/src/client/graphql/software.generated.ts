import * as Types from './types';

import { gql } from '@apollo/client';
import * as Apollo from '@apollo/client';
const defaultOptions = {} as const;
export type SoftwareQueryVariables = Types.Exact<{
  data: Types.GetSoftwaresInput;
}>;


export type SoftwareQuery = { __typename?: 'Query', getSoftwares: { __typename?: 'Softwares', software: Array<{ __typename?: 'Software', id: string, releaseDate: string, nodeId: string, status: Types.SoftwareStatusEnum, changeLog: Array<string>, currentVersion: string, desiredVersion: string, name: string, space: string, notes: string, metricsKeys: Array<string>, createdAt: string, updatedAt: string }> } };

export type UpdateSoftwareMutationVariables = Types.Exact<{
  data: Types.UpdateSoftwareInputDto;
}>;


export type UpdateSoftwareMutation = { __typename?: 'Mutation', updateSoftware: { __typename?: 'StringResponse', message: string } };

export type GetAppsQueryVariables = Types.Exact<{
  data: Types.GetAppsInputDto;
}>;


export type GetAppsQuery = { __typename?: 'Query', getApps?: { __typename?: 'Apps', apps: Array<{ __typename?: 'App', name: string, version: string, tag: string, status: string, resource?: { __typename?: 'AppResource', cpuPercent: number, memoryRssKb: number, diskReadBytes: number, diskWriteBytes: number } | null }> } | null };

export type UpdateWindowQueryVariables = Types.Exact<{
  networkId: Types.Scalars['String']['input'];
}>;


export type UpdateWindowQuery = { __typename?: 'Query', getUpdateWindow?: { __typename?: 'UpdateWindow', networkId: string, enabled: boolean, days: Array<Types.UpdateWeekdayEnum>, startTime: string, durationMinutes: number, timezone: string, updatedAt: string } | null };

export type SetUpdateWindowMutationVariables = Types.Exact<{
  data: Types.SetUpdateWindowInput;
}>;


export type SetUpdateWindowMutation = { __typename?: 'Mutation', setUpdateWindow: { __typename?: 'UpdateWindow', networkId: string, enabled: boolean, days: Array<Types.UpdateWeekdayEnum>, startTime: string, durationMinutes: number, timezone: string, updatedAt: string } };

export type LatestUpdateRunQueryVariables = Types.Exact<{
  networkId: Types.Scalars['String']['input'];
}>;


export type LatestUpdateRunQuery = { __typename?: 'Query', getLatestUpdateRun?: { __typename?: 'UpdateRun', id: string, status: Types.UpdateRunStatusEnum, windowStart: string, windowEnd: string, createdAt: string, updatedAt: string, apps: Array<{ __typename?: 'UpdateRunApp', name: string, pending: number, sent: number, inProgress: number, done: number, failed: number }> } | null };


export const SoftwareDocument = gql`
    query Software($data: GetSoftwaresInput!) {
  getSoftwares(data: $data) {
    software {
      id
      releaseDate
      nodeId
      status
      changeLog
      currentVersion
      desiredVersion
      name
      space
      notes
      metricsKeys
      createdAt
      updatedAt
    }
  }
}
    `;

/**
 * __useSoftwareQuery__
 *
 * To run a query within a React component, call `useSoftwareQuery` and pass it any options that fit your needs.
 * When your component renders, `useSoftwareQuery` returns an object from Apollo Client that contains loading, error, and data properties
 * you can use to render your UI.
 *
 * @param baseOptions options that will be passed into the query, supported options are listed on: https://www.apollographql.com/docs/react/api/react-hooks/#options;
 *
 * @example
 * const { data, loading, error } = useSoftwareQuery({
 *   variables: {
 *      data: // value for 'data'
 *   },
 * });
 */
export function useSoftwareQuery(baseOptions: Apollo.QueryHookOptions<SoftwareQuery, SoftwareQueryVariables> & ({ variables: SoftwareQueryVariables; skip?: boolean; } | { skip: boolean; }) ) {
        const options = {...defaultOptions, ...baseOptions}
        return Apollo.useQuery<SoftwareQuery, SoftwareQueryVariables>(SoftwareDocument, options);
      }
export function useSoftwareLazyQuery(baseOptions?: Apollo.LazyQueryHookOptions<SoftwareQuery, SoftwareQueryVariables>) {
          const options = {...defaultOptions, ...baseOptions}
          return Apollo.useLazyQuery<SoftwareQuery, SoftwareQueryVariables>(SoftwareDocument, options);
        }
// @ts-ignore
export function useSoftwareSuspenseQuery(baseOptions?: Apollo.SuspenseQueryHookOptions<SoftwareQuery, SoftwareQueryVariables>): Apollo.UseSuspenseQueryResult<SoftwareQuery, SoftwareQueryVariables>;
export function useSoftwareSuspenseQuery(baseOptions?: Apollo.SkipToken | Apollo.SuspenseQueryHookOptions<SoftwareQuery, SoftwareQueryVariables>): Apollo.UseSuspenseQueryResult<SoftwareQuery | undefined, SoftwareQueryVariables>;
export function useSoftwareSuspenseQuery(baseOptions?: Apollo.SkipToken | Apollo.SuspenseQueryHookOptions<SoftwareQuery, SoftwareQueryVariables>) {
          const options = baseOptions === Apollo.skipToken ? baseOptions : {...defaultOptions, ...baseOptions}
          return Apollo.useSuspenseQuery<SoftwareQuery, SoftwareQueryVariables>(SoftwareDocument, options);
        }
export type SoftwareQueryHookResult = ReturnType<typeof useSoftwareQuery>;
export type SoftwareLazyQueryHookResult = ReturnType<typeof useSoftwareLazyQuery>;
export type SoftwareSuspenseQueryHookResult = ReturnType<typeof useSoftwareSuspenseQuery>;
export type SoftwareQueryResult = Apollo.QueryResult<SoftwareQuery, SoftwareQueryVariables>;
export const UpdateSoftwareDocument = gql`
    mutation UpdateSoftware($data: UpdateSoftwareInputDto!) {
  updateSoftware(data: $data) {
    message
  }
}
    `;
export type UpdateSoftwareMutationFn = Apollo.MutationFunction<UpdateSoftwareMutation, UpdateSoftwareMutationVariables>;

/**
 * __useUpdateSoftwareMutation__
 *
 * To run a mutation, you first call `useUpdateSoftwareMutation` within a React component and pass it any options that fit your needs.
 * When your component renders, `useUpdateSoftwareMutation` returns a tuple that includes:
 * - A mutate function that you can call at any time to execute the mutation
 * - An object with fields that represent the current status of the mutation's execution
 *
 * @param baseOptions options that will be passed into the mutation, supported options are listed on: https://www.apollographql.com/docs/react/api/react-hooks/#options-2;
 *
 * @example
 * const [updateSoftwareMutation, { data, loading, error }] = useUpdateSoftwareMutation({
 *   variables: {
 *      data: // value for 'data'
 *   },
 * });
 */
export function useUpdateSoftwareMutation(baseOptions?: Apollo.MutationHookOptions<UpdateSoftwareMutation, UpdateSoftwareMutationVariables>) {
        const options = {...defaultOptions, ...baseOptions}
        return Apollo.useMutation<UpdateSoftwareMutation, UpdateSoftwareMutationVariables>(UpdateSoftwareDocument, options);
      }
export type UpdateSoftwareMutationHookResult = ReturnType<typeof useUpdateSoftwareMutation>;
export type UpdateSoftwareMutationResult = Apollo.MutationResult<UpdateSoftwareMutation>;
export type UpdateSoftwareMutationOptions = Apollo.BaseMutationOptions<UpdateSoftwareMutation, UpdateSoftwareMutationVariables>;
export const GetAppsDocument = gql`
    query GetApps($data: GetAppsInputDto!) {
  getApps(data: $data) {
    apps {
      name
      version
      tag
      status
      resource {
        cpuPercent
        memoryRssKb
        diskReadBytes
        diskWriteBytes
      }
    }
  }
}
    `;

/**
 * __useGetAppsQuery__
 *
 * To run a query within a React component, call `useGetAppsQuery` and pass it any options that fit your needs.
 * When your component renders, `useGetAppsQuery` returns an object from Apollo Client that contains loading, error, and data properties
 * you can use to render your UI.
 *
 * @param baseOptions options that will be passed into the query, supported options are listed on: https://www.apollographql.com/docs/react/api/react-hooks/#options;
 *
 * @example
 * const { data, loading, error } = useGetAppsQuery({
 *   variables: {
 *      data: // value for 'data'
 *   },
 * });
 */
export function useGetAppsQuery(baseOptions: Apollo.QueryHookOptions<GetAppsQuery, GetAppsQueryVariables> & ({ variables: GetAppsQueryVariables; skip?: boolean; } | { skip: boolean; }) ) {
        const options = {...defaultOptions, ...baseOptions}
        return Apollo.useQuery<GetAppsQuery, GetAppsQueryVariables>(GetAppsDocument, options);
      }
export function useGetAppsLazyQuery(baseOptions?: Apollo.LazyQueryHookOptions<GetAppsQuery, GetAppsQueryVariables>) {
          const options = {...defaultOptions, ...baseOptions}
          return Apollo.useLazyQuery<GetAppsQuery, GetAppsQueryVariables>(GetAppsDocument, options);
        }
// @ts-ignore
export function useGetAppsSuspenseQuery(baseOptions?: Apollo.SuspenseQueryHookOptions<GetAppsQuery, GetAppsQueryVariables>): Apollo.UseSuspenseQueryResult<GetAppsQuery, GetAppsQueryVariables>;
export function useGetAppsSuspenseQuery(baseOptions?: Apollo.SkipToken | Apollo.SuspenseQueryHookOptions<GetAppsQuery, GetAppsQueryVariables>): Apollo.UseSuspenseQueryResult<GetAppsQuery | undefined, GetAppsQueryVariables>;
export function useGetAppsSuspenseQuery(baseOptions?: Apollo.SkipToken | Apollo.SuspenseQueryHookOptions<GetAppsQuery, GetAppsQueryVariables>) {
          const options = baseOptions === Apollo.skipToken ? baseOptions : {...defaultOptions, ...baseOptions}
          return Apollo.useSuspenseQuery<GetAppsQuery, GetAppsQueryVariables>(GetAppsDocument, options);
        }
export type GetAppsQueryHookResult = ReturnType<typeof useGetAppsQuery>;
export type GetAppsLazyQueryHookResult = ReturnType<typeof useGetAppsLazyQuery>;
export type GetAppsSuspenseQueryHookResult = ReturnType<typeof useGetAppsSuspenseQuery>;
export type GetAppsQueryResult = Apollo.QueryResult<GetAppsQuery, GetAppsQueryVariables>;
export const UpdateWindowDocument = gql`
    query UpdateWindow($networkId: String!) {
  getUpdateWindow(networkId: $networkId) {
    networkId
    enabled
    days
    startTime
    durationMinutes
    timezone
    updatedAt
  }
}
    `;

/**
 * __useUpdateWindowQuery__
 *
 * To run a query within a React component, call `useUpdateWindowQuery` and pass it any options that fit your needs.
 * When your component renders, `useUpdateWindowQuery` returns an object from Apollo Client that contains loading, error, and data properties
 * you can use to render your UI.
 *
 * @param baseOptions options that will be passed into the query, supported options are listed on: https://www.apollographql.com/docs/react/api/react-hooks/#options;
 *
 * @example
 * const { data, loading, error } = useUpdateWindowQuery({
 *   variables: {
 *      networkId: // value for 'networkId'
 *   },
 * });
 */
export function useUpdateWindowQuery(baseOptions: Apollo.QueryHookOptions<UpdateWindowQuery, UpdateWindowQueryVariables> & ({ variables: UpdateWindowQueryVariables; skip?: boolean; } | { skip: boolean; }) ) {
        const options = {...defaultOptions, ...baseOptions}
        return Apollo.useQuery<UpdateWindowQuery, UpdateWindowQueryVariables>(UpdateWindowDocument, options);
      }
export function useUpdateWindowLazyQuery(baseOptions?: Apollo.LazyQueryHookOptions<UpdateWindowQuery, UpdateWindowQueryVariables>) {
          const options = {...defaultOptions, ...baseOptions}
          return Apollo.useLazyQuery<UpdateWindowQuery, UpdateWindowQueryVariables>(UpdateWindowDocument, options);
        }
// @ts-ignore
export function useUpdateWindowSuspenseQuery(baseOptions?: Apollo.SuspenseQueryHookOptions<UpdateWindowQuery, UpdateWindowQueryVariables>): Apollo.UseSuspenseQueryResult<UpdateWindowQuery, UpdateWindowQueryVariables>;
export function useUpdateWindowSuspenseQuery(baseOptions?: Apollo.SkipToken | Apollo.SuspenseQueryHookOptions<UpdateWindowQuery, UpdateWindowQueryVariables>): Apollo.UseSuspenseQueryResult<UpdateWindowQuery | undefined, UpdateWindowQueryVariables>;
export function useUpdateWindowSuspenseQuery(baseOptions?: Apollo.SkipToken | Apollo.SuspenseQueryHookOptions<UpdateWindowQuery, UpdateWindowQueryVariables>) {
          const options = baseOptions === Apollo.skipToken ? baseOptions : {...defaultOptions, ...baseOptions}
          return Apollo.useSuspenseQuery<UpdateWindowQuery, UpdateWindowQueryVariables>(UpdateWindowDocument, options);
        }
export type UpdateWindowQueryHookResult = ReturnType<typeof useUpdateWindowQuery>;
export type UpdateWindowLazyQueryHookResult = ReturnType<typeof useUpdateWindowLazyQuery>;
export type UpdateWindowSuspenseQueryHookResult = ReturnType<typeof useUpdateWindowSuspenseQuery>;
export type UpdateWindowQueryResult = Apollo.QueryResult<UpdateWindowQuery, UpdateWindowQueryVariables>;
export const SetUpdateWindowDocument = gql`
    mutation SetUpdateWindow($data: SetUpdateWindowInput!) {
  setUpdateWindow(data: $data) {
    networkId
    enabled
    days
    startTime
    durationMinutes
    timezone
    updatedAt
  }
}
    `;
export type SetUpdateWindowMutationFn = Apollo.MutationFunction<SetUpdateWindowMutation, SetUpdateWindowMutationVariables>;

/**
 * __useSetUpdateWindowMutation__
 *
 * To run a mutation, you first call `useSetUpdateWindowMutation` within a React component and pass it any options that fit your needs.
 * When your component renders, `useSetUpdateWindowMutation` returns a tuple that includes:
 * - A mutate function that you can call at any time to execute the mutation
 * - An object with fields that represent the current status of the mutation's execution
 *
 * @param baseOptions options that will be passed into the mutation, supported options are listed on: https://www.apollographql.com/docs/react/api/react-hooks/#options-2;
 *
 * @example
 * const [setUpdateWindowMutation, { data, loading, error }] = useSetUpdateWindowMutation({
 *   variables: {
 *      data: // value for 'data'
 *   },
 * });
 */
export function useSetUpdateWindowMutation(baseOptions?: Apollo.MutationHookOptions<SetUpdateWindowMutation, SetUpdateWindowMutationVariables>) {
        const options = {...defaultOptions, ...baseOptions}
        return Apollo.useMutation<SetUpdateWindowMutation, SetUpdateWindowMutationVariables>(SetUpdateWindowDocument, options);
      }
export type SetUpdateWindowMutationHookResult = ReturnType<typeof useSetUpdateWindowMutation>;
export type SetUpdateWindowMutationResult = Apollo.MutationResult<SetUpdateWindowMutation>;
export type SetUpdateWindowMutationOptions = Apollo.BaseMutationOptions<SetUpdateWindowMutation, SetUpdateWindowMutationVariables>;
export const LatestUpdateRunDocument = gql`
    query LatestUpdateRun($networkId: String!) {
  getLatestUpdateRun(networkId: $networkId) {
    id
    status
    windowStart
    windowEnd
    createdAt
    updatedAt
    apps {
      name
      pending
      sent
      inProgress
      done
      failed
    }
  }
}
    `;

/**
 * __useLatestUpdateRunQuery__
 *
 * To run a query within a React component, call `useLatestUpdateRunQuery` and pass it any options that fit your needs.
 * When your component renders, `useLatestUpdateRunQuery` returns an object from Apollo Client that contains loading, error, and data properties
 * you can use to render your UI.
 *
 * @param baseOptions options that will be passed into the query, supported options are listed on: https://www.apollographql.com/docs/react/api/react-hooks/#options;
 *
 * @example
 * const { data, loading, error } = useLatestUpdateRunQuery({
 *   variables: {
 *      networkId: // value for 'networkId'
 *   },
 * });
 */
export function useLatestUpdateRunQuery(baseOptions: Apollo.QueryHookOptions<LatestUpdateRunQuery, LatestUpdateRunQueryVariables> & ({ variables: LatestUpdateRunQueryVariables; skip?: boolean; } | { skip: boolean; }) ) {
        const options = {...defaultOptions, ...baseOptions}
        return Apollo.useQuery<LatestUpdateRunQuery, LatestUpdateRunQueryVariables>(LatestUpdateRunDocument, options);
      }
export function useLatestUpdateRunLazyQuery(baseOptions?: Apollo.LazyQueryHookOptions<LatestUpdateRunQuery, LatestUpdateRunQueryVariables>) {
          const options = {...defaultOptions, ...baseOptions}
          return Apollo.useLazyQuery<LatestUpdateRunQuery, LatestUpdateRunQueryVariables>(LatestUpdateRunDocument, options);
        }
// @ts-ignore
export function useLatestUpdateRunSuspenseQuery(baseOptions?: Apollo.SuspenseQueryHookOptions<LatestUpdateRunQuery, LatestUpdateRunQueryVariables>): Apollo.UseSuspenseQueryResult<LatestUpdateRunQuery, LatestUpdateRunQueryVariables>;
export function useLatestUpdateRunSuspenseQuery(baseOptions?: Apollo.SkipToken | Apollo.SuspenseQueryHookOptions<LatestUpdateRunQuery, LatestUpdateRunQueryVariables>): Apollo.UseSuspenseQueryResult<LatestUpdateRunQuery | undefined, LatestUpdateRunQueryVariables>;
export function useLatestUpdateRunSuspenseQuery(baseOptions?: Apollo.SkipToken | Apollo.SuspenseQueryHookOptions<LatestUpdateRunQuery, LatestUpdateRunQueryVariables>) {
          const options = baseOptions === Apollo.skipToken ? baseOptions : {...defaultOptions, ...baseOptions}
          return Apollo.useSuspenseQuery<LatestUpdateRunQuery, LatestUpdateRunQueryVariables>(LatestUpdateRunDocument, options);
        }
export type LatestUpdateRunQueryHookResult = ReturnType<typeof useLatestUpdateRunQuery>;
export type LatestUpdateRunLazyQueryHookResult = ReturnType<typeof useLatestUpdateRunLazyQuery>;
export type LatestUpdateRunSuspenseQueryHookResult = ReturnType<typeof useLatestUpdateRunSuspenseQuery>;
export type LatestUpdateRunQueryResult = Apollo.QueryResult<LatestUpdateRunQuery, LatestUpdateRunQueryVariables>;