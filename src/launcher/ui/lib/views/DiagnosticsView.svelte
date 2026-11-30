<script lang="ts">
	import { onMount } from 'svelte';
	import { app } from '$lib/stores/app.svelte';
	import { t } from '$lib/i18n/index.svelte';
	import { Badge, Button, PanelCard, SectionHeader, Select, TextInput, ToggleSwitch } from '$lib/components/ui';

	let autoRefresh = $state(false);
	let logSearch = $state('');
	let logLevel = $state('all');
	let logViewerEl = $state<HTMLDivElement | null>(null);

	const levelOptions = $derived([
		{ value: 'all', label: t('diagnostics.levelAll') },
		{ value: 'warn', label: t('diagnostics.levelWarn') },
		{ value: 'error', label: t('diagnostics.levelError') }
	]);

	const logLines = $derived(app.selectedLogLines ?? app.diagData?.logTail ?? app.logTail ?? []);

	const logFileOptions = $derived.by(() => {
		const opts = [{ value: 'grml.log', label: 'grml.log' }];
		for (const f of app.logFiles) {
			if (f.name !== 'grml.log') opts.push({ value: f.name, label: f.name });
		}
		return opts;
	});

	const filteredLines = $derived.by(() => {
		const q = logSearch.trim().toLowerCase();
		return logLines.filter((line) => {
			const up = line.toUpperCase();
			const isErr = up.includes('[ERROR]') || up.includes('[FATAL]') || up.includes('[CRASHGUARD]');
			const isWarn = up.includes('[WARN]');
			if (logLevel === 'error' && !isErr) return false;
			if (logLevel === 'warn' && !isErr && !isWarn) return false;
			if (q && !line.toLowerCase().includes(q)) return false;
			return true;
		});
	});

	const shortSha = $derived.by(() => {
		const sha = app.discovery?.gameSha256 || 'N/A';
		return sha.length > 20 ? `${sha.slice(0, 10)}...${sha.slice(-8)}` : sha;
	});

	const statusBadgeInfo = $derived.by(() => {
		const dd = app.diagData;
		if (!dd) return { text: t('diagnostics.statusIdle'), variant: 'default' as const };
		if (dd.running) {
			return {
				text: t('diagnostics.statusRunning', { pids: dd.pids.join(', '), time: dd.checkedAt }),
				variant: 'ready' as const
			};
		}
		if (dd.exitedUnexpectedly || (dd.suspects || []).some((s) => s.severity === 'crash')) {
			return {
				text: t('diagnostics.statusCrashed', { time: dd.checkedAt }),
				variant: 'warn' as const
			};
		}
		return {
			text: t('diagnostics.statusIdleAt', { time: dd.checkedAt }),
			variant: 'default' as const
		};
	});

	onMount(() => {
		app.startDiagnosticsPolling(() => autoRefresh);
		app.fetchLogFiles();
	});

	async function copySha() {
		if (!app.discovery?.gameSha256) return;
		await navigator.clipboard.writeText(app.discovery.gameSha256);
		app.setStatus(t('diagnostics.copiedShaStatus'));
	}

	async function copyLog() {
		await navigator.clipboard.writeText(logLines.join('\n'));
		app.setStatus(t('diagnostics.copiedLogStatus', { count: logLines.length }));
	}

	async function disableSuspectMod(modId: string, modName: string) {
		const modObj = app.discovery?.mods.find((m) => m.id === modId);
		if (!modObj) return;
		modObj.enabled = false;
		await app.saveGrmlIni();
		await app.fetchState();
		await app.pollDiagnostics(false, false);
		app.setStatus(t('diagnostics.disabledModStatus', { name: modName }));
	}

	async function refreshLogs(checkEvents = false) {
		await app.pollDiagnostics(checkEvents, true);
		await app.fetchLogFiles();
		await app.selectLog(app.selectedLogName);
	}

	function lineClass(line: string): string {
		const up = line.toUpperCase();
		if (up.includes('[ERROR]') || up.includes('[FATAL]') || up.includes('[CRASHGUARD]')) {
			return 'log-line log-line-error';
		}
		if (up.includes('[WARN]')) return 'log-line log-line-warn';
		return 'log-line log-line-info';
	}
</script>

<div class="panel diag-panel">
	<div class="diag-header">
		<div>
			<h2 style="margin:0;">{t('diagnostics.title')}</h2>
			<div class="muted" style="font-size:12px;margin-top:3px;">
				{@html t('diagnostics.subtitle')}
			</div>
		</div>
		<div class="diag-header-actions">
			<Badge variant={statusBadgeInfo.variant}>{statusBadgeInfo.text}</Badge>
			<ToggleSwitch bind:checked={autoRefresh} label={t('diagnostics.autoRefresh')} />
			<Button size="sm" onclick={() => refreshLogs(true)}>{t('diagnostics.scanCrashEvents')}</Button>
			<Button size="sm" onclick={() => refreshLogs(false)}>{t('diagnostics.refreshBtn')}</Button>
		</div>
	</div>

	{#if app.discovery}
		<div class="diag-grid">
			<div class="diag-card">
				<div class="diag-label">{t('diagnostics.wrsrBuild')}</div>
				<div class="diag-val">
					{app.discovery.gameVersion}
					{#if app.discovery.peFileVersion && app.discovery.peFileVersion !== app.discovery.gameVersion}
						<span class="muted" style="font-size:11px;">(PE {app.discovery.peFileVersion})</span>
					{/if}
				</div>
				<div class="diag-sub">
					PE {app.discovery.peTimestamp} · {app.discovery.peSizeOfImage}
					{#if app.discovery.peEntryPoint}
						· EP {app.discovery.peEntryPoint}
					{/if}
				</div>
			</div>
			<!-- svelte-ignore a11y_click_events_have_key_events -->
			<!-- svelte-ignore a11y_no_static_element_interactions -->
			<div
				class="diag-card"
				style="cursor:pointer;"
				title={t('diagnostics.shaTooltip', { sha: app.discovery.gameSha256 || 'N/A' })}
				onclick={copySha}
			>
				<div class="diag-label">{t('diagnostics.shaLabel')}</div>
				<div class="diag-val">{shortSha}</div>
				<div class="diag-sub">{t('diagnostics.shaSub')}</div>
			</div>
			<div class="diag-card" title={app.discovery.loaderDir}>
				<div class="diag-label">{t('diagnostics.runtimeCore')}</div>
				<div class="diag-val">{app.discovery.loaderDir.split(/[\\/]/).slice(-2).join('\\')}</div>
				<div class="diag-sub">{app.discovery.loaderDir}</div>
			</div>
			{#if app.discovery.dataDir}
				<div class="diag-card" title={app.discovery.dataDir}>
					<div class="diag-label">{t('diagnostics.appDataLabel')}</div>
					<div class="diag-val">{app.discovery.dataDir.split(/[\\/]/).slice(-2).join('\\')}</div>
					<div class="diag-sub">{app.discovery.dataDir}</div>
				</div>
			{/if}
		</div>
	{/if}

	<SectionHeader title={t('diagnostics.crashSection')} />
	<div style="margin-bottom:14px;">
		{#if (app.diagData?.suspects || []).length === 0}
			<PanelCard tone="ready">
				<div class="control-label" style="color:var(--green);">
					{t('diagnostics.healthy')}
				</div>
			</PanelCard>
		{:else}
			<div class="schema-form">
				{#each app.diagData?.suspects || [] as s, idx (idx)}
					<PanelCard tone={s.severity === 'crash' ? 'danger' : 'default'}>
						<div class="suspect-row">
							<div>
								<div>
									<Badge variant={s.severity === 'warn' ? 'grml' : 'warn'}>
										{s.severity.toUpperCase()}
									</Badge>
									<strong style="margin-left:6px;">{s.modName}</strong>
									<span class="muted">({s.source})</span>
								</div>
								<div class="control-tip" style="margin-top:4px;">
									{s.reason}
									{#if s.faultingModule}
										· <code>{s.faultingModule}</code>
									{/if}
								</div>
							</div>
							{#if s.modId}
								{@const modObj = app.discovery?.mods.find((m) => m.id === s.modId)}
								{#if modObj?.enabled}
									<Button size="sm" onclick={() => disableSuspectMod(s.modId!, s.modName)}>
										{t('diagnostics.disableMod')}
									</Button>
								{/if}
							{/if}
						</div>
					</PanelCard>
				{/each}
			</div>
		{/if}
	</div>

	<div class="diag-log-toolbar">
		<div class="diag-section-hdr" style="margin:0;">{@html t('diagnostics.runtimeLogTitle')}</div>
		<div class="diag-log-controls">
			<Select value={app.selectedLogName} options={logFileOptions} onchange={(v) => app.selectLog(v)} />
			<TextInput bind:value={logSearch} width="190px" placeholder={t('diagnostics.filterLogPlaceholder')} />
			<Select bind:value={logLevel} options={levelOptions} />
			<Button size="sm" onclick={copyLog}>{t('diagnostics.copyLog')}</Button>
		</div>
	</div>

	<div class="log-viewer" bind:this={logViewerEl}>
		{#if filteredLines.length === 0}
			<div class="muted">
				{logLines.length === 0
					? t('diagnostics.logEmpty')
					: t('diagnostics.logNoMatches')}
			</div>
		{:else}
			{#each filteredLines as line, idx (idx)}
				<div class={lineClass(line)}>{line}</div>
			{/each}
		{/if}
	</div>
</div>

<style>
	.suspect-row {
		display: flex;
		justify-content: space-between;
		align-items: center;
		gap: 10px;
	}
</style>
