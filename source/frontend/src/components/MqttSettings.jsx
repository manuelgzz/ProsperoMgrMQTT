import { useEffect, useState } from 'react'
import Button from './Button.jsx'
import Toggle from './Toggle.jsx'
import Pill from './Pill.jsx'
import { SettingsSection, SettingsRow } from './SettingsKit.jsx'
import { api } from '../lib/api.js'
import { useI18n } from '../lib/i18n.jsx'

const inputClass = 'h-9 w-full rounded-lg border border-panel-border bg-bg/45 px-3 text-sm text-text outline-none focus:border-accent disabled:opacity-50'

export default function MqttSettings() {
  const { t } = useI18n()
  const [form, setForm] = useState(null)
  const [status, setStatus] = useState(null)
  const [password, setPassword] = useState('')
  const [replacePassword, setReplacePassword] = useState(false)
  const [saving, setSaving] = useState(false)
  const [error, setError] = useState('')
  const [pollError, setPollError] = useState('')

  useEffect(() => {
    let active = true
    let initialized = false
    let pending = false
    const refresh = () => {
      if (pending) return
      pending = true
      api.mqtt.settings().then((data) => {
        if (!active) return
        setStatus(data)
        setPollError('')
        if (!initialized) {
          initialized = true
          setForm({ enabled: data.enabled, url: data.url, username: data.username })
          setError('')
        }
      }).catch((e) => {
        if (active) setPollError(e.message)
      }).finally(() => { pending = false })
    }
    refresh()
    const timer = setInterval(refresh, 3000)
    return () => { active = false; clearInterval(timer) }
  }, [])

  const update = (key, value) => setForm((old) => ({ ...old, [key]: value }))
  const save = async () => {
    setSaving(true)
    setError('')
    try {
      const data = await api.mqtt.save({ ...form, url: form.url.trim(), password: replacePassword ? password : '', replace_password: replacePassword })
      setStatus(data)
      setPollError('')
      setForm({ enabled: data.enabled, url: data.url, username: data.username })
      setPassword('')
      setReplacePassword(false)
    } catch (e) {
      setError(e.message)
    } finally {
      setSaving(false)
    }
  }
  const state = status?.state || 'disabled'
  return (
    <SettingsSection title={t('settings.mqttTitle')} description={t('settings.mqttDesc')}>
      <SettingsRow title={t('settings.mqttEnabled')} control={
        <Toggle checked={Boolean(form?.enabled)} onChange={(value) => update('enabled', value)}
          disabled={!form || saving} label={t('settings.mqttEnabled')} />
      } />
      <SettingsRow title={t('settings.mqttStatus')} control={
        <Pill tone={state === 'connected' ? 'ok' : 'neutral'}>{t('settings.mqttState.' + state)}</Pill>
      } />
      {form && (
        <div className="grid gap-3 py-3">
          <label className="grid gap-1 text-sm font-semibold text-text">
            {t('settings.mqttBroker')}
            <input className={inputClass} dir="ltr" value={form.url} placeholder="mqtt://192.168.1.10:1883"
              disabled={saving} onChange={(e) => update('url', e.target.value)} autoComplete="off" />
          </label>
          <label className="grid gap-1 text-sm font-semibold text-text">
            {t('settings.mqttUsername')}
            <input className={inputClass} dir="ltr" value={form.username} disabled={saving}
              onChange={(e) => update('username', e.target.value)} autoComplete="off" maxLength={255} />
          </label>
          <label className="grid gap-1 text-sm font-semibold text-text">
            {t('settings.mqttPassword')}
            <input className={inputClass} dir="ltr" type="password" value={password} disabled={saving}
              onChange={(e) => { setPassword(e.target.value); setReplacePassword(true) }}
              placeholder={status?.has_password ? '••••••••' : ''} autoComplete="new-password" maxLength={1024} />
          </label>
          {status?.has_password && (
            <label className="flex items-center gap-2 text-sm text-text-dim">
              <input type="checkbox" checked={replacePassword} disabled={saving}
                onChange={(e) => { setReplacePassword(e.target.checked); if (!e.target.checked) setPassword('') }} />
              {t('settings.mqttReplacePassword')}
            </label>
          )}
          <div className="text-xs text-text-dim">{t('settings.mqttLanOnly')}</div>
        </div>
      )}
      {(error || pollError || status?.error) && <p className="my-2 text-sm text-err" role="alert">{error || pollError || status?.error}</p>}
      <div className="flex justify-end pt-2">
        <Button tone="neutral" size="sm" disabled={!form || saving} onClick={save}>
          {saving ? t('common.working') : t('common.save')}
        </Button>
      </div>
    </SettingsSection>
  )
}
