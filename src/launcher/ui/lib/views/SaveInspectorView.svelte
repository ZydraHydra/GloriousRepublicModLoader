<script lang="ts">
	import { app } from '$lib/stores/app.svelte';
	import { t } from '$lib/i18n/index.svelte';
	import { openExternalUrl, openFolder, copyText } from '$lib/utils';
	import {
		Badge,
		Button,
		EmptyState,
		PanelCard,
		SectionHeader,
		SplitLayout,
		TextInput,
		ToggleSwitch
	} from '$lib/components/ui';
	import Sparkline from '$lib/components/charts/Sparkline.svelte';
	import LineChart from '$lib/components/charts/LineChart.svelte';
	import BarChart from '$lib/components/charts/BarChart.svelte';
	import DonutChart from '$lib/components/charts/DonutChart.svelte';
	import VirtualList from '$lib/components/charts/VirtualList.svelte';
	import type { StatSample, TradeRow, SaveInstalledMod } from '$lib/stores/app.svelte';

	type Tab = 'overview' | 'economy' | 'population' | 'workshop';

	const PALETTE = [
		'var(--gold)',
		'#4f8cc9',
		'var(--green)',
		'var(--crimson)',
		'#9b6dd4',
		'var(--warn)',
		'#5fb8b0',
		'#d98a3d',
		'#8e96a3'
	];

	let searchQuery = $state('');
	let missingOnly = $state(false);
	let activeTab = $state<Tab>('overview');

	// Workshop list state
	let wsSearch = $state('');
	let wsSort = $state<string>('type');
	let collapsedGroups = $state<Record<string, boolean>>({});

	// Batch download state (missing Workshop items)
	const BATCH_CONFIRM_THRESHOLD = 15;
	let confirmBatch = $state(false);
	let pendingBatchKind = $state<'install' | 'page'>('install');

	const filteredSaves = $derived.by(() => {
		const q = searchQuery.trim().toLowerCase();
		return (app.savesData?.saves || []).filter((s) => {
			if (missingOnly && (s.missingWorkshopIds || []).length === 0) return false;
			if (q && !s.name.toLowerCase().includes(q)) return false;
			return true;
		});
	});

	const selectedSave = $derived(
		(app.savesData?.saves || []).find((s) => s.path === app.selectedSavePath) ?? null
	);

	// Reset the inline batch confirmation whenever the selected save changes.
	$effect(() => {
		selectedSave?.path;
		confirmBatch = false;
	});

	const modNameByWsId = $derived.by(() => {
		const map = new Map<string, string>();
		for (const m of app.discovery?.mods || []) {
			if (m.workshopId) map.set(String(m.workshopId), m.name);
		}
		return map;
	});

	// ---- Statistics derivations -------------------------------------------------
	const stats = $derived(selectedSave?.stats ?? null);
	const history = $derived(stats?.history ?? []);
	const hasHistory = $derived(history.length > 0);
	const latest = $derived.by<StatSample | null>(() => {
		if (!stats) return null;
		if (stats.hasCurrent) return stats.current;
		if (history.length > 0) return history[history.length - 1];
		return null;
	});

	const labels = $derived(history.map((h) => `${h.y}/${h.d}`));

	function statusVal(s: StatSample | null | undefined, idx: number): number {
		if (!s || !s.status) return 0;
		for (const pair of s.status) if (pair[0] === idx) return pair[1];
		return 0;
	}
	function pop(s: StatSample): number {
		return s.adults + s.small + s.medium;
	}
	function money(s: StatSample): number {
		return s.loanRub || s.loanUsd;
	}

	function aggregateTrade(rows: TradeRow[] | undefined): { label: string; value: number }[] {
		const map = new Map<string, number>();
		for (const r of rows ?? []) {
			const v = r[2] || r[1] || 0;
			map.set(r[0], (map.get(r[0]) ?? 0) + v);
		}
		return [...map.entries()]
			.map(([label, value]) => ({ label, value }))
			.sort((a, b) => b.value - a.value);
	}

	const popSeries = $derived(history.map(pop));
	const loanSeries = $derived(history.map(money));
	const happinessSeries = $derived(history.map((h) => statusVal(h, 0)));

	const topImports = $derived(aggregateTrade(latest?.impRub).slice(0, 8));
	const topExports = $derived(aggregateTrade(latest?.expRub).slice(0, 8));

	const eduDonut = $derived.by(() => {
		const s = latest;
		if (!s) return [];
		return [
			{ label: t('saves.stats.noEducation'), value: s.noEdu, color: PALETTE[3] },
			{ label: t('saves.stats.basicEducation'), value: s.basicEdu, color: PALETTE[1] },
			{ label: t('saves.stats.higherEducation'), value: s.highEdu, color: PALETTE[0] }
		];
	});

	const elecDonut = $derived.by(() => {
		const s = latest;
		if (!s) return [];
		return [
			{ label: t('saves.stats.elecNone'), value: s.elecNone, color: PALETTE[8] },
			{ label: t('saves.stats.elecRadio'), value: s.elecRadio, color: PALETTE[3] },
			{ label: t('saves.stats.elecTV'), value: s.elecTV, color: PALETTE[1] },
			{ label: t('saves.stats.elecComputer'), value: s.elecComp, color: PALETTE[0] }
		];
	});

	const ageBars = $derived.by(() => {
		const s = latest;
		if (!s) return [];
		return [
			{ label: t('saves.stats.adults'), value: s.adults, color: PALETTE[0] },
			{ label: t('saves.stats.parents'), value: s.parents, color: PALETTE[1] },
			{ label: t('saves.stats.smallChildren'), value: s.small, color: PALETTE[2] },
			{ label: t('saves.stats.mediumChildren'), value: s.medium, color: PALETTE[5] }
		];
	});

	const statusBars = $derived.by(() => {
		const s = latest;
		if (!s) return [];
		return ['happiness', 'food', 'health', 'loyalty', 'alcohol', 'culture', 'sports', 'religion', 'clothing']
			.map((k, i) => ({
				label: t(`saves.stats.status.${k}`),
				value: statusVal(s, i),
				color: PALETTE[i % PALETTE.length]
			}))
			.filter((d) => d.value > 0);
	});

	const vitalBars = $derived.by(() => {
		const s = latest;
		if (!s) return [];
		return [
			{ label: t('saves.stats.births'), value: s.born, color: PALETTE[2] },
			{ label: t('saves.stats.deaths'), value: s.dead, color: PALETTE[3] },
			{ label: t('saves.stats.immigration'), value: s.immSov + s.immAfr, color: PALETTE[1] }
		].filter((d) => d.value > 0);
	});

	// ---- Workshop list rows (virtualized) --------------------------------------
	type WsRow =
		| { kind: 'header'; group: string; count: number }
		| { kind: 'item'; mod: SaveInstalledMod };

	const wsRows = $derived.by<WsRow[]>(() => {
		const mods = selectedSave?.installedMods ?? [];
		const q = wsSearch.trim().toLowerCase();
		const filtered = mods.filter((m) => {
			if (!q) return true;
			const title = (m.title || modNameByWsId.get(String(m.id)) || '').toLowerCase();
			return title.includes(q) || String(m.id).includes(q);
		});

		const rows: WsRow[] = [];
		const pushGroup = (group: string, items: typeof filtered) => {
			if (items.length === 0) return;
			const isCollapsed = !q && collapsedGroups[group];
			rows.push({ kind: 'header', group, count: items.length });
			if (isCollapsed) return;
			for (const m of items) rows.push({ kind: 'item', mod: m });
		};

		if (wsSort === 'type') {
			const byType = new Map<string, typeof filtered>();
			for (const m of filtered) {
				const g = m.itemType?.trim() || t('saves.ws.groupOther');
				if (!byType.has(g)) byType.set(g, []);
				byType.get(g)!.push(m);
			}
			const groups = [...byType.entries()].sort((a, b) => a[0].localeCompare(b[0]));
			for (const [g, items] of groups) {
				items.sort((a, b) =>
					(a.title || modNameByWsId.get(String(a.id)) || String(a.id)).localeCompare(
						b.title || modNameByWsId.get(String(b.id)) || String(b.id)
					)
				);
				pushGroup(g, items);
			}
		} else {
			const sorted = [...filtered].sort((a, b) => {
				if (wsSort === 'assets') return (b.assets?.length ?? 0) - (a.assets?.length ?? 0);
				return (a.title || modNameByWsId.get(String(a.id)) || String(a.id)).localeCompare(
					b.title || modNameByWsId.get(String(b.id)) || String(b.id)
				);
			});
			for (const m of sorted) rows.push({ kind: 'item', mod: m });
		}
		return rows;
	});

	function toggleGroup(group: string) {
		collapsedGroups = { ...collapsedGroups, [group]: !collapsedGroups[group] };
	}

	const wsGroups = $derived.by(() => {
		const set = new Set<string>();
		for (const r of wsRows) if (r.kind === 'header') set.add(r.group);
		return [...set];
	});
	const wsItemCount = $derived(wsRows.filter((r) => r.kind === 'item').length);
	const wsSearching = $derived(wsSearch.trim().length > 0);
	const wsAllCollapsed = $derived(
		wsGroups.length > 0 && !wsSearching && wsGroups.every((g) => collapsedGroups[g])
	);
	function setAllGroups(collapse: boolean) {
		const next: Record<string, boolean> = {};
		for (const g of wsGroups) next[g] = collapse;
		collapsedGroups = next;
	}

	// ---- Formatting helpers ----------------------------------------------------
	const intFmt = new Intl.NumberFormat(undefined, { maximumFractionDigits: 0 });
	function fmtInt(v: number): string {
		return intFmt.format(Math.round(v || 0));
	}
	function fmtMoney(v: number): string {
		return intFmt.format(Math.round(v || 0));
	}
	function fmtPct(v: number): string {
		return `${Math.round((v || 0) * 100)}%`;
	}

	async function copyMissing(ids: string[]) {
		await navigator.clipboard.writeText(ids.join('\n'));
		app.setStatus(t('saves.copiedMissingStatus', { count: ids.length }));
	}

	async function copyPath(p: string) {
		if (await copyText(p)) app.setStatus(t('common.copiedPath'));
	}

	function steamUrl(id: string) {
		return `steam://url/CommunityFilePage/${encodeURIComponent(id)}`;
	}
	function webUrl(id: string) {
		return `https://steamcommunity.com/sharedfiles/filedetails/?id=${encodeURIComponent(id)}`;
	}
	function steamInstallUrl(id: string) {
		return `steam://install/${encodeURIComponent(id)}`;
	}

	/** Launches one protocol URL per id, staggered so Steam isn't hammered at once. */
	async function launchBatch(ids: string[], kind: 'install' | 'page') {
		if (ids.length === 0) return;
		const make = kind === 'install' ? steamInstallUrl : steamUrl;
		app.setStatus(
			kind === 'install'
				? t('saves.subscribingAll', { count: ids.length })
				: t('saves.openingAll', { count: ids.length })
		);
		for (let i = 0; i < ids.length; i++) {
			void openExternalUrl(make(ids[i]));
			if (i < ids.length - 1) await new Promise((r) => setTimeout(r, 250));
		}
	}

	function requestBatch(ids: string[], kind: 'install' | 'page') {
		if (ids.length > BATCH_CONFIRM_THRESHOLD) {
			pendingBatchKind = kind;
			confirmBatch = true;
			return;
		}
		void launchBatch(ids, kind);
	}
	function colorForType(type?: string): string {
		const s = (type || '').trim();
		if (!s) return PALETTE[8];
		let h = 0;
		for (let i = 0; i < s.length; i++) h = (h * 31 + s.charCodeAt(i)) >>> 0;
		return PALETTE[h % PALETTE.length];
	}
</script>

<SplitLayout>
	{#snippet toolbar()}
		<TextInput bind:value={searchQuery} placeholder={t('saves.searchPlaceholder')} />
		<ToggleSwitch bind:checked={missingOnly} label={t('saves.missingOnly')} />
		<Button size="sm" onclick={() => app.fetchSaves()}>{t('saves.refreshBtn')}</Button>
	{/snippet}

	{#snippet list()}
		{#if app.savesLoading}
			<EmptyState message={t('saves.scanning')} />
		{:else if !app.savesData}
			<EmptyState>
				{@html t('saves.emptyPrompt')}
			</EmptyState>
		{:else if !app.savesData.ok}
			<EmptyState message={app.savesData.error || t('saves.scanFailed')} />
		{:else if filteredSaves.length === 0}
			<EmptyState message={t('saves.noMatching')} />
		{:else}
			{#each filteredSaves as save (save.path)}
				{@const missingCount = (save.missingWorkshopIds || []).length}
				{@const errCount = (save.errors || []).length}
				<!-- svelte-ignore a11y_click_events_have_key_events -->
				<!-- svelte-ignore a11y_no_static_element_interactions -->
				<div
					class="save-row"
					class:selected={save.path === app.selectedSavePath}
					onclick={() => {
						app.selectedSavePath = save.path;
						app.selectedSaveName = save.name;
					}}
				>
					<div class="save-row-main">
						<div class="mod-title">{save.name}</div>
						<div class="mod-sub">
							{save.lastModifiedDisplay || t('saves.unknownTime')} · {t('saves.workshopItemsCount', { count: (save.referencedWorkshopIds || []).length })}
						</div>
					</div>
					<Badge variant={missingCount > 0 || errCount > 0 ? 'warn' : 'ready'}>
						{save.status}
					</Badge>
				</div>
			{/each}
		{/if}
	{/snippet}

	{#snippet inspector()}
		{#if !selectedSave}
			<EmptyState message={t('saves.emptySelection')} />
		{:else}
			{@const refs = selectedSave.referencedWorkshopIds || []}
			{@const missing = selectedSave.missingWorkshopIds || []}
			{@const installed = selectedSave.installedMods || []}
			{@const errors = selectedSave.errors || []}
			{@const installedCount = refs.length - missing.length}
			{@const hasIssue = errors.length > 0 || missing.length > 0}
			{@const sizeMb = selectedSave.totalBytes
				? `${(selectedSave.totalBytes / (1024 * 1024)).toFixed(1)} MB`
				: '—'}
			{@const inGameDate =
				selectedSave.inGameYear && selectedSave.inGameYear > 0
					? t('saves.inGameDateValue', { year: selectedSave.inGameYear, day: selectedSave.inGameDay || 0 })
					: ''}

			<div class="save-hero">
				<div class="save-hero-top">
					<div class="save-hero-title">
						<h2>{selectedSave.displayName || selectedSave.name}</h2>
						<Badge variant={hasIssue ? 'warn' : 'ready'}>{selectedSave.status}</Badge>
					</div>
					<Button
						variant="primary"
						size="sm"
						disabled={app.launchLocked}
						onclick={() => app.launchWrsr(selectedSave.name)}
						title={t('saves.launchSaveTip', { save: selectedSave.name })}
					>
						{t('saves.launchSaveBtn')}
					</Button>
				</div>
				<div class="hero-meta">
					{#if inGameDate}
						<div class="hero-chip">
							<span class="hero-chip-label">{t('saves.inGameDateLabel')}</span>
							<span class="hero-chip-val">{inGameDate}</span>
						</div>
					{/if}
					<div class="hero-chip">
						<span class="hero-chip-label">{t('saves.lastPlayedShort')}</span>
						<span class="hero-chip-val">{selectedSave.lastModifiedDisplay || t('common.unknown')}</span>
					</div>
					<div class="hero-chip">
						<span class="hero-chip-label">{t('saves.workshopModsLabel')}</span>
						<span class="hero-chip-val">{t('saves.installedOfTotal', { installed: installedCount, total: refs.length })}</span>
					</div>
					<div class="hero-chip">
						<span class="hero-chip-label">{t('saves.saveSizeLabel')}</span>
						<span class="hero-chip-val">{t('saves.saveSizeValue', { size: sizeMb, files: selectedSave.fileCount || 0 })}</span>
					</div>
					{#if selectedSave.worldSize}
						<div class="hero-chip">
							<span class="hero-chip-label">{t('saves.mapSizeLabel')}</span>
							<span class="hero-chip-val">{selectedSave.worldSize}</span>
						</div>
					{/if}
					{#if selectedSave.originalMapName}
						<div class="hero-chip">
							<span class="hero-chip-label">{t('saves.mapTemplateLabel')}</span>
							<span class="hero-chip-val">{selectedSave.originalMapName}</span>
						</div>
					{/if}
					{#if selectedSave.headerVersion}
						<div class="hero-chip">
							<span class="hero-chip-label">{t('saves.headerFormatLabel')}</span>
							<span class="hero-chip-val">v{selectedSave.headerVersion}</span>
						</div>
					{/if}
					<div class="hero-chip hero-chip-actions">
						<button
							type="button"
							class="hero-link"
							title={selectedSave.path || ''}
							onclick={() => copyPath(selectedSave.path)}
						>
							{t('saves.pathChip')}
						</button>
						{#if selectedSave.path}
							<button type="button" class="hero-link" onclick={() => openFolder(selectedSave.path)}>
								{t('common.openFolder')}
							</button>
						{/if}
					</div>
				</div>
			</div>

			{#if errors.length > 0}
				<div style="margin-bottom:12px;">
					<PanelCard tone="danger">
						<div class="control-label" style="color:var(--danger);">{t('saves.integrityIssues')}</div>
						<div class="insp-meta" style="color:var(--text);">{errors.join(' · ')}</div>
					</PanelCard>
				</div>
			{/if}

			{#if missing.length > 0}
				<SectionHeader title={t('saves.missingItemsHeader', { count: missing.length })} tone="danger">
					{#snippet actions()}
						<div class="batch-actions">
							{#if confirmBatch}
								<span class="batch-confirm-text">{t('saves.confirmBatch', { count: missing.length })}</span>
								<Button size="sm" onclick={() => (confirmBatch = false)}>{t('saves.cancel')}</Button>
								<Button
									variant="primary"
									size="sm"
									onclick={() => {
										confirmBatch = false;
										void launchBatch(missing, pendingBatchKind);
									}}
								>
									{t('saves.confirm')}
								</Button>
							{:else}
								<Button size="sm" onclick={() => copyMissing(missing)}>
									{t('saves.copyMissingIds')}
								</Button>
								<Button size="sm" onclick={() => requestBatch(missing, 'page')}>
									{t('saves.openAllPages')}
								</Button>
								<Button variant="primary" size="sm" onclick={() => requestBatch(missing, 'install')}>
									{t('saves.downloadAll')}
								</Button>
							{/if}
						</div>
					{/snippet}
				</SectionHeader>
				<div class="schema-form" style="margin-bottom:14px;">
					{#each missing as id (id)}
						<div class="missing-ws-row">
							<strong style="font-family:var(--mono);font-size:12px;">{id}</strong>
							<div class="missing-ws-actions">
								<Button size="sm" onclick={() => openExternalUrl(steamUrl(id))}>
									{t('saves.steamClient')}
								</Button>
								<Button size="sm" onclick={() => openExternalUrl(webUrl(id))}>
									{t('saves.webPage')}
								</Button>
							</div>
						</div>
					{/each}
				</div>
			{/if}

			<!-- Tabs -->
			<div class="insp-tabs stat-tabs">
				<button class="stat-tab" class:active={activeTab === 'overview'} onclick={() => (activeTab = 'overview')}>
					{t('saves.tab.overview')}
				</button>
				<button class="stat-tab" class:active={activeTab === 'economy'} onclick={() => (activeTab = 'economy')}>
					{t('saves.tab.economy')}
				</button>
				<button class="stat-tab" class:active={activeTab === 'population'} onclick={() => (activeTab = 'population')}>
					{t('saves.tab.population')}
				</button>
				<button class="stat-tab" class:active={activeTab === 'workshop'} onclick={() => (activeTab = 'workshop')}>
					{t('saves.tab.workshop')}
					<span class="stat-tab-count">{installed.length}</span>
				</button>
			</div>

			{#if activeTab === 'overview'}
				{#if !hasHistory && !latest}
					<EmptyState message={t('saves.stats.noHistory')} />
				{:else}
					<div class="metric-grid">
						{#snippet metric(label: string, value: string, values: number[], color: string)}
							<div class="metric-card" style={`--accent:${color};`}>
								<div class="metric-label"><span class="metric-dot"></span>{label}</div>
								<div class="metric-value">{value}</div>
								{#if values.length > 1}
									<div class="metric-spark"><Sparkline {values} {color} width={140} height={34} /></div>
								{/if}
							</div>
						{/snippet}
						{@render metric(
							t('saves.stats.population'),
							fmtInt(latest ? pop(latest) : 0),
							popSeries,
							PALETTE[0]
						)}
						{@render metric(
							t('saves.stats.loanBalance'),
							fmtMoney(latest ? money(latest) : 0),
							loanSeries,
							PALETTE[3]
						)}
						{@render metric(
							t('saves.stats.happiness'),
							fmtPct(statusVal(latest, 0)),
							happinessSeries,
							PALETTE[2]
						)}
						{@render metric(
							t('saves.stats.higherEducation'),
							fmtInt(latest?.highEdu ?? 0),
							history.map((h) => h.highEdu),
							PALETTE[1]
						)}
						{@render metric(
							t('saves.stats.unemployment'),
							fmtInt(latest?.unemp ?? 0),
							history.map((h) => h.unemp),
							PALETTE[5]
						)}
						{@render metric(
							t('saves.stats.tourism'),
							fmtInt(latest?.tour ?? 0),
							history.map((h) => h.tour),
							PALETTE[6]
						)}
					</div>

					{#if hasHistory}
						<SectionHeader title={t('saves.stats.populationTrend')} />
						<PanelCard>
							<LineChart
								series={[{ label: t('saves.stats.population'), color: PALETTE[0], values: popSeries }]}
								{labels}
								formatValue={(v) => fmtInt(v)}
							/>
						</PanelCard>
					{/if}
				{/if}

			{:else if activeTab === 'economy'}
				{#if !hasHistory && !latest}
					<EmptyState message={t('saves.stats.noHistory')} />
				{:else}
					<SectionHeader title={t('saves.stats.loanBalance')} />
					<PanelCard>
						<LineChart
							series={[
								{ label: t('saves.stats.loanBalance'), color: PALETTE[3], values: loanSeries },
								{ label: t('saves.stats.loanInterest'), color: PALETTE[5], values: history.map((h) => h.intRub || h.intUsd) }
							]}
							{labels}
							formatValue={(v) => fmtMoney(v)}
						/>
					</PanelCard>

					<SectionHeader title={t('saves.stats.tourismSpend')} />
					<PanelCard>
						<LineChart
							series={[{ label: t('saves.stats.tourismSpend'), color: PALETTE[6], values: history.map((h) => h.tourRub || h.tourUsd) }]}
							{labels}
							formatValue={(v) => fmtMoney(v)}
						/>
					</PanelCard>

					<div class="two-col">
						<div>
							<SectionHeader title={t('saves.stats.topImports')} />
							<PanelCard>
								<BarChart data={topImports} formatValue={(v) => fmtMoney(v)} />
							</PanelCard>
						</div>
						<div>
							<SectionHeader title={t('saves.stats.topExports')} />
							<PanelCard>
								<BarChart data={topExports} formatValue={(v) => fmtMoney(v)} />
							</PanelCard>
						</div>
					</div>
				{/if}

			{:else if activeTab === 'population'}
				{#if !latest}
					<EmptyState message={t('saves.stats.noHistory')} />
				{:else}
					<div class="two-col donut-row">
						<div>
							<SectionHeader title={t('saves.stats.educationTitle')} />
							<PanelCard>
								<div class="donut-flex">
									<DonutChart
										data={eduDonut}
										centerValue={fmtInt((latest?.noEdu ?? 0) + (latest?.basicEdu ?? 0) + (latest?.highEdu ?? 0))}
										centerLabel={t('saves.stats.citizens')}
									/>
									<div class="legend">
										{#each eduDonut as d (d.label)}
											<div class="legend-row">
												<span class="legend-dot" style={`background:${d.color}`}></span>
												<span class="legend-label">{d.label}</span>
												<span class="legend-val">{fmtInt(d.value)}</span>
											</div>
										{/each}
									</div>
								</div>
							</PanelCard>
						</div>
						<div>
							<SectionHeader title={t('saves.stats.electronicsTitle')} />
							<PanelCard>
								<div class="donut-flex">
									<DonutChart
										data={elecDonut}
										centerValue={fmtInt(
											(latest?.elecNone ?? 0) + (latest?.elecRadio ?? 0) + (latest?.elecTV ?? 0) + (latest?.elecComp ?? 0)
										)}
										centerLabel={t('saves.stats.citizens')}
									/>
									<div class="legend">
										{#each elecDonut as d (d.label)}
											<div class="legend-row">
												<span class="legend-dot" style={`background:${d.color}`}></span>
												<span class="legend-label">{d.label}</span>
												<span class="legend-val">{fmtInt(d.value)}</span>
											</div>
										{/each}
									</div>
								</div>
							</PanelCard>
						</div>
					</div>

					<div class="two-col">
						<div>
							<SectionHeader title={t('saves.stats.ageTitle')} />
							<PanelCard>
								<BarChart data={ageBars} formatValue={(v) => fmtInt(v)} />
							</PanelCard>
						</div>
						<div>
							<SectionHeader title={t('saves.stats.vitalTitle')} />
							<PanelCard>
								<BarChart data={vitalBars} formatValue={(v) => fmtInt(v)} />
							</PanelCard>
						</div>
					</div>

					{#if statusBars.length > 0}
						<SectionHeader title={t('saves.stats.statusTitle')} />
						<PanelCard>
							<BarChart data={statusBars} formatValue={(v) => fmtPct(v)} />
						</PanelCard>
					{/if}
				{/if}

			{:else if activeTab === 'workshop'}
				<div class="ws-toolbar">
					<div class="ws-search">
						<TextInput bind:value={wsSearch} placeholder={t('saves.ws.searchPlaceholder')} />
						{#if wsSearching}
							<button class="ws-clear" title="×" onclick={() => (wsSearch = '')}>×</button>
						{/if}
					</div>
					<div class="ws-seg" role="group" aria-label={t('saves.ws.sortLabel')}>
						<button class:active={wsSort === 'type'} onclick={() => (wsSort = 'type')}>
							{t('saves.ws.sortType')}
						</button>
						<button class:active={wsSort === 'name'} onclick={() => (wsSort = 'name')}>
							{t('saves.ws.sortName')}
						</button>
						<button class:active={wsSort === 'assets'} onclick={() => (wsSort = 'assets')}>
							{t('saves.ws.sortAssets')}
						</button>
					</div>
				</div>

				{#if installed.length === 0}
					<EmptyState message={refs.length === 0 ? t('saves.noRefsInHeader') : t('saves.noRefsInstalled')} />
				{:else if wsRows.length === 0}
					<EmptyState message={t('saves.ws.noMatches')} />
				{:else}
					<div class="ws-summary">
						<span class="ws-summary-text">
							{wsGroups.length > 0
								? t('saves.ws.summary', { items: wsItemCount, groups: wsGroups.length })
								: t('saves.ws.itemsCount', { count: wsItemCount })}
						</span>
						{#if wsGroups.length > 1 && !wsSearching}
							<button class="ws-collapse-all" onclick={() => setAllGroups(!wsAllCollapsed)}>
								{wsAllCollapsed ? t('saves.ws.expandAll') : t('saves.ws.collapseAll')}
							</button>
						{/if}
					</div>
					<VirtualList items={wsRows} rowHeight={56} height="560px">
						{#snippet children(row)}
							{#if row.kind === 'header'}
								<button class="ws-group-head" onclick={() => toggleGroup(row.group)}>
									<span class="ws-chevron" class:collapsed={!wsSearching && collapsedGroups[row.group]}>▾</span>
									<span class="ws-group-name">{row.group}</span>
									<span class="ws-group-count">{row.count}</span>
								</button>
							{:else}
								{@const im = row.mod}
								{@const knownName = modNameByWsId.get(String(im.id))}
								{@const title = im.title || knownName || t('saves.workshopItemFallback')}
								{@const assetCount = (im.assets || []).length}
								<div class="ws-item">
									<span class="ws-accent" style={`background:${colorForType(im.itemType)}`}></span>
									<div class="ws-main">
										<span class="ws-title" title={title}>{title}</span>
										<span class="ws-id">{im.id}</span>
									</div>
									<div class="ws-badges">
										{#if assetCount > 0}
											<Badge>{t('saves.assetsPrefix', { assets: assetCount })}</Badge>
										{/if}
									</div>
									<div class="ws-actions">
										<button
											class="ws-action"
											title={t('saves.steamShort')}
											onclick={() => openExternalUrl(steamUrl(String(im.id)))}
										>
											{t('saves.steamShort')}
										</button>
										<button
											class="ws-action"
											title={t('saves.webShort')}
											onclick={() => openExternalUrl(webUrl(String(im.id)))}
										>
											{t('saves.webShort')}
										</button>
									</div>
								</div>
							{/if}
						{/snippet}
					</VirtualList>
				{/if}
			{/if}
		{/if}
	{/snippet}
</SplitLayout>

<style>
	.stat-tabs {
		gap: 4px;
		margin-bottom: 14px;
		border-bottom: 1px solid var(--border);
		padding-bottom: 0;
	}
	.stat-tab {
		display: inline-flex;
		align-items: center;
		gap: 6px;
		background: none;
		border: none;
		border-bottom: 2px solid transparent;
		color: var(--muted);
		font-size: 12px;
		font-weight: 600;
		padding: 7px 11px;
		cursor: pointer;
		transition: color 0.12s ease, border-color 0.12s ease;
		margin-bottom: -1px;
	}
	.stat-tab:hover {
		color: var(--text);
	}
	.stat-tab.active {
		color: var(--gold-bright);
		border-bottom-color: var(--gold);
	}
	.stat-tab-count {
		background: #282c34;
		color: var(--gold-bright);
		border-radius: 10px;
		padding: 0 7px;
		font-size: 10px;
		font-weight: 700;
	}

	.metric-grid {
		display: grid;
		grid-template-columns: repeat(auto-fit, minmax(150px, 1fr));
		gap: 8px;
		margin-bottom: 14px;
	}
	.metric-card {
		background: var(--panel);
		border: 1px solid var(--border);
		border-radius: 6px;
		padding: 9px 11px;
		min-width: 0;
		overflow: hidden;
	}
	.metric-label {
		font-size: 10px;
		color: var(--muted);
		text-transform: uppercase;
		letter-spacing: 0.5px;
		display: flex;
		align-items: center;
		gap: 6px;
	}
	.metric-dot {
		width: 7px;
		height: 7px;
		border-radius: 2px;
		background: var(--accent, var(--gold));
		flex-shrink: 0;
		box-shadow: 0 0 6px color-mix(in srgb, var(--accent, var(--gold)) 55%, transparent);
	}
	.metric-value {
		font-size: 18px;
		font-weight: 700;
		color: var(--gold-bright);
		margin-top: 2px;
		font-variant-numeric: tabular-nums;
		line-height: 1.15;
	}
	.metric-spark {
		margin-top: 6px;
		opacity: 0.9;
	}

	.two-col {
		display: grid;
		grid-template-columns: repeat(auto-fit, minmax(240px, 1fr));
		gap: 12px;
	}
	.donut-flex {
		display: flex;
		align-items: center;
		gap: 16px;
		flex-wrap: wrap;
	}
	.legend {
		display: flex;
		flex-direction: column;
		gap: 5px;
		flex: 1 1 120px;
		min-width: 0;
	}
	.legend-row {
		display: flex;
		align-items: center;
		gap: 7px;
		font-size: 11px;
	}
	.legend-dot {
		width: 9px;
		height: 9px;
		border-radius: 2px;
		flex-shrink: 0;
	}
	.legend-label {
		color: var(--text);
		overflow: hidden;
		text-overflow: ellipsis;
		white-space: nowrap;
	}
	.legend-val {
		margin-left: auto;
		color: var(--gold-bright);
		font-weight: 600;
		font-variant-numeric: tabular-nums;
	}

	/* ── Batch download actions (missing items) ──────────────────────────── */
	.batch-actions {
		display: flex;
		align-items: center;
		justify-content: flex-end;
		gap: 6px;
		flex-wrap: wrap;
	}
	.batch-confirm-text {
		font-size: 11px;
		font-weight: 600;
		color: var(--danger);
	}

	/* ── Save hero (Overview header) ─────────────────────────────────────── */
	.save-hero {
		background: linear-gradient(180deg, var(--panel-elev) 0%, var(--panel) 100%);
		border: 1px solid var(--border);
		border-left: 3px solid var(--gold);
		border-radius: 8px;
		padding: 12px 14px;
		margin-bottom: 14px;
	}
	.save-hero-top {
		display: flex;
		align-items: center;
		justify-content: space-between;
		gap: 14px;
		flex-wrap: wrap;
	}
	.save-hero-title {
		display: flex;
		align-items: center;
		gap: 9px;
		flex-wrap: wrap;
		min-width: 0;
	}
	.save-hero-title h2 {
		margin: 0;
		color: var(--gold-bright);
		font-size: 16px;
		line-height: 1.2;
		overflow: hidden;
		text-overflow: ellipsis;
		white-space: nowrap;
	}
	.hero-meta {
		display: grid;
		grid-template-columns: repeat(auto-fit, minmax(150px, 1fr));
		gap: 8px 14px;
		margin-top: 12px;
		padding-top: 11px;
		border-top: 1px solid var(--border);
	}
	.hero-chip {
		display: flex;
		flex-direction: column;
		gap: 1px;
		min-width: 0;
	}
	.hero-chip-label {
		font-size: 9px;
		color: var(--muted);
		text-transform: uppercase;
		letter-spacing: 0.5px;
	}
	.hero-chip-val {
		font-size: 12px;
		font-weight: 600;
		color: var(--text);
		overflow: hidden;
		text-overflow: ellipsis;
		white-space: nowrap;
		font-variant-numeric: tabular-nums;
	}
	.hero-chip-actions {
		flex-direction: row;
		align-items: center;
		gap: 10px;
	}
	.hero-link {
		background: none;
		border: none;
		padding: 0;
		color: var(--gold);
		font-size: 11px;
		font-weight: 600;
		cursor: pointer;
		border-bottom: 1px dotted var(--border-strong);
	}
	.hero-link:hover {
		color: var(--gold-bright);
		border-bottom-color: var(--gold);
	}

	/* ── Workshop tab ────────────────────────────────────────────────────── */
	.ws-toolbar {
		display: flex;
		gap: 10px;
		align-items: center;
		margin-bottom: 10px;
		flex-wrap: wrap;
	}
	.ws-search {
		position: relative;
		flex: 1 1 200px;
		min-width: 0;
		display: flex;
	}
	.ws-search :global(.ui-input) {
		padding-right: 26px;
	}
	.ws-clear {
		position: absolute;
		right: 6px;
		top: 50%;
		transform: translateY(-50%);
		width: 18px;
		height: 18px;
		border: none;
		border-radius: 9px;
		background: var(--panel-elev);
		color: var(--muted);
		font-size: 13px;
		line-height: 1;
		cursor: pointer;
		display: flex;
		align-items: center;
		justify-content: center;
	}
	.ws-clear:hover {
		color: var(--text);
		background: var(--border-strong);
	}
	.ws-seg {
		display: inline-flex;
		background: #0f1114;
		border: 1px solid var(--border);
		border-radius: 5px;
		padding: 2px;
		gap: 2px;
		flex: 0 0 auto;
	}
	.ws-seg button {
		background: none;
		border: none;
		color: var(--muted);
		font-size: 11px;
		font-weight: 600;
		padding: 4px 10px;
		border-radius: 4px;
		cursor: pointer;
		transition: background 0.12s ease, color 0.12s ease;
		white-space: nowrap;
	}
	.ws-seg button:hover {
		color: var(--text);
	}
	.ws-seg button.active {
		background: rgba(212, 168, 83, 0.16);
		color: var(--gold-bright);
	}
	.ws-summary {
		display: flex;
		align-items: center;
		justify-content: space-between;
		gap: 10px;
		margin-bottom: 8px;
	}
	.ws-summary-text {
		font-size: 11px;
		color: var(--muted);
		font-variant-numeric: tabular-nums;
	}
	.ws-collapse-all {
		background: none;
		border: none;
		padding: 0;
		color: var(--gold);
		font-size: 11px;
		font-weight: 600;
		cursor: pointer;
	}
	.ws-collapse-all:hover {
		color: var(--gold-bright);
		text-decoration: underline;
	}
	.ws-group-head {
		display: flex;
		align-items: center;
		gap: 8px;
		width: 100%;
		height: calc(100% - 4px);
		margin-top: 2px;
		background: var(--panel-alt);
		border: 1px solid var(--border);
		border-radius: 5px;
		color: var(--text);
		font-size: 12px;
		font-weight: 700;
		padding: 0 11px;
		cursor: pointer;
		text-align: left;
		transition: border-color 0.12s ease, background 0.12s ease;
	}
	.ws-group-head:hover {
		border-color: var(--gold);
		background: var(--panel-elev);
	}
	.ws-chevron {
		color: var(--gold);
		transition: transform 0.15s ease;
		display: inline-block;
	}
	.ws-chevron.collapsed {
		transform: rotate(-90deg);
	}
	.ws-group-name {
		overflow: hidden;
		text-overflow: ellipsis;
		white-space: nowrap;
	}
	.ws-group-count {
		margin-left: auto;
		background: #282c34;
		color: var(--gold-bright);
		border-radius: 10px;
		padding: 1px 8px;
		font-size: 11px;
		font-weight: 700;
	}
	.ws-item {
		display: flex;
		align-items: center;
		gap: 10px;
		width: 100%;
		height: calc(100% - 4px);
		margin-top: 2px;
		padding: 0 10px;
		background: var(--panel);
		border: 1px solid var(--border);
		border-radius: 6px;
		transition: border-color 0.12s ease, background 0.12s ease;
	}
	.ws-item:hover {
		border-color: var(--border-strong);
		background: var(--panel-alt);
	}
	.ws-accent {
		width: 3px;
		align-self: stretch;
		border-radius: 3px;
		flex-shrink: 0;
		margin: 6px 0;
	}
	.ws-main {
		min-width: 0;
		flex: 1 1 auto;
		display: flex;
		flex-direction: column;
		justify-content: center;
		gap: 1px;
		overflow: hidden;
	}
	.ws-title {
		font-size: 12px;
		font-weight: 600;
		color: var(--text);
		overflow: hidden;
		text-overflow: ellipsis;
		white-space: nowrap;
	}
	.ws-id {
		font-family: var(--mono);
		font-size: 10px;
		color: var(--muted);
	}
	.ws-badges {
		display: flex;
		gap: 5px;
		flex-shrink: 0;
	}
	.ws-actions {
		display: flex;
		gap: 5px;
		flex-shrink: 0;
	}
	.ws-action {
		background: var(--panel-elev);
		border: 1px solid var(--border-strong);
		color: var(--muted);
		border-radius: 4px;
		padding: 3px 8px;
		font-size: 11px;
		font-weight: 600;
		cursor: pointer;
		transition: all 0.12s ease;
	}
	.ws-action:hover {
		border-color: var(--gold);
		color: var(--gold-bright);
	}
</style>