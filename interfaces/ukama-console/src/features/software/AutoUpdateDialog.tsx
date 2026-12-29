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
  WEEKDAYS,
  browserTimezone,
  isClockTime,
  isEndAfterStart,
  timezoneOptions,
} from './updateWindow';

const schema = z
  .object({
    enabled: z.boolean(),
    days: z.array(z.nativeEnum(UpdateWeekdayEnum)),
    startTime: z.string().regex(CLOCK_TIME, 'Enter a start time'),
    endTime: z.string().regex(CLOCK_TIME, 'Enter an end time'),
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
    if (!isClockTime(v.startTime) || !isClockTime(v.endTime)) return;
    // A window that is being turned off keeps whatever hours it already has.
    const ok = v.enabled
      ? isEndAfterStart(v.startTime, v.endTime)
      : v.startTime !== v.endTime;
    if (ok) return;
    ctx.addIssue({
      code: z.ZodIssueCode.custom,
      path: ['endTime'],
      message: v.enabled
        ? 'End time must be after the start time'
        : 'End time must differ from the start time',
    });
  });

type FormValues = z.infer<typeof schema>;

export interface AutoUpdateDialogWindow {
  enabled: boolean;
  days: UpdateWeekdayEnum[];
  startTime: string;
  endTime: string;
  timezone: string;
}

const ACTIVE_DAY_SX = {
  borderColor: 'var(--uk-ac)',
  color: 'var(--uk-ac-dark)',
  background: 'var(--uk-ac-soft)',
  '&:hover': { background: 'var(--uk-ac-soft)' },
} as const;

const RULES = [
  'An update run starts only inside the window, on the days you pick.',
  'Every online node in the network is reserved before the run starts.',
  'Apps update one at a time, on all nodes.',
  'A run that has started finishes, even if the window closes first.',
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
      endTime: current?.endTime || '04:00',
      timezone: defaultTimezone,
    },
  });
  const enabled = useWatch({ control, name: 'enabled' });
  const days = useWatch({ control, name: 'days' });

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
          endTime: values.endTime,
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
              New app versions install during the window below.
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
          style={{ display: 'grid', gridTemplateColumns: '1fr 1fr', gap: 14 }}
        >
          <Field label="Start time" required error={errors.startTime?.message}>
            <TextInput
              type="time"
              invalid={Boolean(errors.startTime)}
              {...register('startTime')}
            />
          </Field>
          <Field label="End time" required error={errors.endTime?.message}>
            <TextInput
              type="time"
              invalid={Boolean(errors.endTime)}
              {...register('endTime')}
            />
          </Field>
        </div>

        <Field label="Timezone" required error={errors.timezone?.message}>
          <SelectInput
            invalid={Boolean(errors.timezone)}
            options={timezones.map((tz) => ({ value: tz, label: tz }))}
            {...register('timezone')}
          />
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
