/*
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * Copyright (c) 2026-present, Ukama Inc.
 */
'use client';

import { useMemo, useState } from 'react';
import { zodResolver } from '@hookform/resolvers/zod';
import { useForm, useWatch } from 'react-hook-form';
import { z } from 'zod';
import Button from '@mui/material/Button';
import Chip from '@mui/material/Chip';
import CircularProgress from '@mui/material/CircularProgress';
import Stack from '@mui/material/Stack';
import Switch from '@mui/material/Switch';

import {
  UpdateWindowDocument,
  useSetUpdateWindowMutation,
} from '@/client/graphql/software.generated';
import { UpdateWeekdayEnum } from '@/client/graphql/types';
import AppModal from '@/components/AppModal';
import { Field, SelectInput, TextInput } from '@/components/form/FormField';
import { useToast } from '@/components/ToastProvider';

import {
  CLOCK_TIME,
  DURATIONS,
  WEEKDAYS,
  browserTimezone,
  timezoneOptions,
} from './updateWindow';

const isDuration = (minutes: number): boolean =>
  DURATIONS.some((d) => d.minutes === minutes);

const schema = z
  .object({
    enabled: z.boolean(),
    days: z.array(z.nativeEnum(UpdateWeekdayEnum)),
    startTime: z.string().regex(CLOCK_TIME, 'Enter a start time'),
    durationMinutes: z.number().refine(isDuration, 'Pick a duration'),
    timezone: z.string().min(1, 'Pick a timezone'),
  })
  .superRefine((v, ctx) => {
    if (v.enabled && v.days.length === 0) {
      ctx.addIssue({
        code: z.ZodIssueCode.custom,
        path: ['days'],
        message: 'Pick at least one day',
      });
    }
  });

type FormValues = z.infer<typeof schema>;

export interface AutoUpdateDialogWindow {
  enabled: boolean;
  days: UpdateWeekdayEnum[];
  startTime: string;
  durationMinutes: number;
  timezone: string;
}

const ACTIVE_DAY_SX = {
  borderColor: 'var(--uk-ac)',
  color: 'var(--uk-ac-dark)',
  background: 'var(--uk-ac-soft)',
  '&:hover': { background: 'var(--uk-ac-soft)' },
} as const;

const DEFAULT_DURATION = 60;

const RULES = [
  'A run starts at the start time, on the days you pick.',
  'Every online node in the network is reserved before any app updates.',
  'If the nodes cannot be reserved within the duration, the run is skipped.',
  'The duration is tentative. A run that has started finishes, even if it takes longer.',
];

export default function AutoUpdateDialog({
  networkId,
  current,
  onClose,
}: Readonly<{
  networkId: string;
  current: AutoUpdateDialogWindow | null;
  onClose: () => void;
}>) {
  const toast = useToast();
  const [submitError, setSubmitError] = useState<string | null>(null);

  const defaultTimezone = current?.timezone || browserTimezone();
  const timezones = useMemo(
    () => timezoneOptions(defaultTimezone),
    [defaultTimezone],
  );

  const {
    control,
    register,
    handleSubmit,
    setValue,
    trigger,
    formState: { errors, isSubmitted },
  } = useForm<FormValues>({
    resolver: zodResolver(schema),
    defaultValues: {
      enabled: current?.enabled ?? true,
      days: current?.days ?? [],
      startTime: current?.startTime || '01:00',
      durationMinutes:
        current && isDuration(current.durationMinutes)
          ? current.durationMinutes
          : DEFAULT_DURATION,
      timezone: defaultTimezone,
    },
  });
  const enabled = useWatch({ control, name: 'enabled' });
  const days = useWatch({ control, name: 'days' });
  const duration = useWatch({ control, name: 'durationMinutes' });

  const [setWindow, { loading }] = useSetUpdateWindowMutation({
    refetchQueries: [{ query: UpdateWindowDocument, variables: { networkId } }],
    awaitRefetchQueries: true,
    onCompleted: (res) => {
      toast(
        res.setUpdateWindow.enabled
          ? 'Auto-update is on.'
          : 'Auto-update is off.',
      );
      onClose();
    },
    onError: (err) => setSubmitError(err.message),
  });

  const toggleDay = (day: UpdateWeekdayEnum) => {
    const next = days.includes(day)
      ? days.filter((d) => d !== day)
      : [...days, day];
    setValue('days', next, { shouldValidate: true, shouldDirty: true });
  };

  const onSubmit = (values: FormValues) => {
    setSubmitError(null);
    void setWindow({
      variables: {
        data: {
          networkId,
          enabled: values.enabled,
          days: WEEKDAYS.filter((d) => values.days.includes(d.value)).map(
            (d) => d.value,
          ),
          startTime: values.startTime,
          durationMinutes: values.durationMinutes,
          timezone: values.timezone,
        },
      },
    });
  };

  return (
    <AppModal
      title="Auto-update"
      width={500}
      onClose={onClose}
      footer={
        <>
          <Button
            color="inherit"
            sx={{ color: 'var(--uk-ink-3)' }}
            onClick={onClose}
            disabled={loading}
          >
            Cancel
          </Button>
          <Button
            variant="contained"
            startIcon={
              loading ? (
                <CircularProgress size={16} color="inherit" />
              ) : undefined
            }
            disabled={loading}
            onClick={() => void handleSubmit(onSubmit)()}
          >
            {loading ? 'Saving…' : 'Save'}
          </Button>
        </>
      }
    >
      <form onSubmit={(e) => void handleSubmit(onSubmit)(e)}>
        <div
          style={{
            display: 'flex',
            alignItems: 'center',
            justifyContent: 'space-between',
            gap: 14,
            margin: '0 0 18px',
          }}
        >
          <div>
            <div style={{ fontSize: 14, fontWeight: 600 }}>
              Update nodes automatically
            </div>
            <div style={{ fontSize: 13, color: 'var(--uk-ink-2)' }}>
              New app versions install on the days and at the time below.
            </div>
          </div>
          <Switch
            edge="end"
            checked={enabled}
            onChange={(e) => {
              setValue('enabled', e.target.checked, { shouldDirty: true });
              if (isSubmitted) void trigger();
            }}
            slotProps={{
              input: { 'aria-label': 'Update nodes automatically' },
            }}
          />
        </div>

        <Field label="Days" required={enabled} error={errors.days?.message}>
          <Stack direction="row" gap={1} flexWrap="wrap">
            {WEEKDAYS.map((d) => (
              <Chip
                key={d.value}
                variant="chipFilter"
                clickable
                label={d.short}
                aria-pressed={days.includes(d.value)}
                onClick={() => toggleDay(d.value)}
                sx={days.includes(d.value) ? ACTIVE_DAY_SX : undefined}
              />
            ))}
          </Stack>
        </Field>

        <div
          style={{ display: 'grid', gridTemplateColumns: '150px 1fr', gap: 14 }}
        >
          <Field label="Start time" required error={errors.startTime?.message}>
            <TextInput
              type="time"
              invalid={Boolean(errors.startTime)}
              {...register('startTime')}
            />
          </Field>
          <Field label="Timezone" required error={errors.timezone?.message}>
            <SelectInput
              invalid={Boolean(errors.timezone)}
              options={timezones.map((tz) => ({ value: tz, label: tz }))}
              {...register('timezone')}
            />
          </Field>
        </div>

        <Field
          label="Tentative duration"
          required
          error={errors.durationMinutes?.message}
        >
          <Stack
            direction="row"
            gap={1}
            flexWrap="wrap"
            role="radiogroup"
            aria-label="Tentative duration"
          >
            {DURATIONS.map((d) => (
              <Chip
                key={d.minutes}
                variant="chipFilter"
                clickable
                role="radio"
                label={d.label}
                aria-checked={duration === d.minutes}
                onClick={() =>
                  setValue('durationMinutes', d.minutes, {
                    shouldValidate: true,
                    shouldDirty: true,
                  })
                }
                sx={duration === d.minutes ? ACTIVE_DAY_SX : undefined}
              />
            ))}
          </Stack>
        </Field>

        <div
          style={{
            fontSize: 13,
            color: 'var(--uk-ink-2)',
            lineHeight: 1.6,
            marginTop: 6,
          }}
        >
          <div style={{ fontWeight: 600, color: 'var(--uk-ink)' }}>
            How it works
          </div>
          <ul style={{ margin: '6px 0 0', paddingLeft: 18 }}>
            {RULES.map((rule) => (
              <li key={rule}>{rule}</li>
            ))}
          </ul>
        </div>

        {submitError && <div className="ff-err">{submitError}</div>}
      </form>
    </AppModal>
  );
}
