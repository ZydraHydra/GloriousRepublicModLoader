<script lang="ts">
	import { app, type ModItem } from '$lib/stores/app.svelte';
	import { t } from '$lib/i18n/index.svelte';
	import { compareVersionsDesc } from '$lib/utils';
	import { marquee } from '$lib/marquee';
	import { Badge, Button, Select, SplitLayout, TextInput, ToggleSwitch } from '$lib/components/ui';
	import ModInspector from './ModInspector.svelte';

	let searchQuery = $state('');
	let abiFilter = $state('all');
	let versionFilter = $state('all');

	const abiOptions = $derived.by(() => {
		const seen = new Set<string>();
		for (const m of app.discovery?.mods || []) {
			if (m.abi) seen.add(m.abi);
		}
		const opts = [{ value: 'all', label: t('mods.allAbis') }];
		for (const abi of seen) {
			opts.push({ value: abi, label: abi });
		}
		return opts;
	});

	const versionOptions = $derived.by(() => {
		const versions = new Set<string>();
		let hasUnspecified = false;
		for (const m of app.discovery?.mods || []) {
			const list = (m.supportedGameVersions || []).filter(Boolean);
			if (list.length === 0) hasUnspecified = true;
			else list.forEach((v) => versions.add(v));
		}
		const opts = [{ value: 'all', label: t('mods.allVersions') }];
		for (const v of [...versions].sort(compareVersionsDesc)) {
			opts.push({ value: v, label: v });
		}
		if (hasUnspecified) opts.push({ value: '__unspecified__', label: t('mods.unspecifiedVersion') });
		return opts;
	});

	const filteredMods = $derived.by(() => {
		const q = searchQuery.trim().toLowerCase();
		return (app.discovery?.mods || []).filter((m) => {
			if (abiFilter !== 'all' && m.abi !== abiFilter) return false;
			if (versionFilter !== 'all') {
				const supported = (m.supportedGameVersions || []).filter(Boolean);
				if (versionFilter === '__unspecified__') {
					if (supported.length > 0) return false;
				} else if (!supported.includes(versionFilter)) {
					return false;
				}
			}
			if (!q) return true;
			return (
				(m.displayName || '').toLowerCase().includes(q) ||
				m.name.toLowerCase().includes(q) ||
				m.id.toLowerCase().includes(q) ||
				(m.author || '').toLowerCase().includes(q) ||
				(m.workshopId || '').includes(q)
			);
		});
	});

	const selectedMod = $derived(
		(app.discovery?.mods || []).find((m) => m.id === app.selectedModId) ?? null
	);

	const hasActiveFilter = $derived(
		searchQuery.trim() !== '' || abiFilter !== 'all' || versionFilter !== 'all'
	);

	// Per-mod explanation of why a chosen position was overridden. A mod is only
	// listed when one of ITS OWN manifest edges (dependencies / loadAfter /
	// loadBefore) is inverted by the chosen order — innocent neighbors that merely
	// shifted are not flagged. Each entry names the other mod and the relation so
	// the tooltip reads e.g. 'Loads after "Realism Core" — this mod depends on it.'
	const constrainedReasons = $derived.by(() => {
		const mods = app.discovery?.mods || [];
		const byId = new Map(mods.map((m) => [m.id, m]));
		const enabled = mods.filter((m) => m.enabled && !m.blocked && m.loadOrder > 0);
		const pos = new Map<string, number>();
		for (const m of enabled) pos.set(m.id, m.userRank ?? Number.MAX_SAFE_INTEGER);
		const p = (id: string) => pos.get(id) ?? Number.MAX_SAFE_INTEGER;
		const name = (id: string) =>
			byId.get(id)?.displayName?.trim() || byId.get(id)?.name?.trim() || id;

		const reasons = new Map<string, string[]>();
		const add = (id: string, msg: string) => {
			const arr = reasons.get(id);
			if (arr) arr.push(msg);
			else reasons.set(id, [msg]);
		};
		// `before` must load before `after`; if the user inverted them, explain both.
		const violate = (
			before: string,
			after: string,
			msgBefore: string,
			msgAfter: string
		) => {
			if (p(after) < p(before)) {
				add(before, msgBefore);
				add(after, msgAfter);
			}
		};
		for (const m of enabled) {
			for (const d of m.dependencies || [])
				violate(
					d,
					m.id,
					t('loadOrder.reasonDependedOn', { mod: name(m.id) }),
					t('loadOrder.reasonDependency', { mod: name(d) })
				);
			for (const y of m.loadAfter || [])
				violate(
					y,
					m.id,
					t('loadOrder.reasonLoadAfterTarget', { mod: name(m.id) }),
					t('loadOrder.reasonLoadAfter', { mod: name(y) })
				);
			for (const z of m.loadBefore || [])
				violate(
					m.id,
					z,
					t('loadOrder.reasonLoadBefore', { mod: name(z) }),
					t('loadOrder.reasonLoadBeforeTarget', { mod: name(m.id) })
				);
		}
		return reasons;
	});

	function orderTip(mod: ModItem): string {
		const rs = constrainedReasons.get(mod.id);
		if (rs && rs.length > 0) return t('loadOrder.constrainedTip') + '\n' + rs.join('\n');
		return t('loadOrder.resolvedTip', { n: mod.loadOrder });
	}

	// Enabled mods (in current array order) are the only ones that participate in
	// load order. Disabled mods keep their place and get no reorder controls.
	const enabledIndex = $derived.by(() => {
		const m = new Map<string, number>();
		(app.discovery?.mods || [])
			.filter((x) => x.enabled && !x.blocked)
			.forEach((x, i) => m.set(x.id, i));
		return m;
	});
	const enabledCount = $derived(enabledIndex.size);

	function moveMod(id: string, delta: number) {
		app.moveMod(id, delta);
	}

	// Click-to-edit the order number: click #n → text input → Enter/blur commits.
	let editingId = $state<string | null>(null);
	let editValue = $state('');

	function startEdit(mod: ModItem) {
		editingId = mod.id;
		editValue = String(mod.loadOrder);
	}

	// Focus + select the order input as soon as it mounts.
	function focusOrderInput(node: HTMLInputElement) {
		node.focus();
		node.select();
	}

	function commitOrder(id: string) {
		if (editingId !== id) return; // already committed (e.g. blur after Enter)
		const raw = editValue.trim();
		editingId = null;
		const n = Number.parseInt(raw, 10);
		if (!Number.isFinite(n)) return;
		app.moveModTo(id, n - 1); // 1-based entry → 0-based index
	}

	function toggleMod(mod: ModItem, checked: boolean) {
		if (mod.blocked) return;
		mod.enabled = checked;
		app.saveGrmlIni();
	}

	async function enableAll() {
		if (!app.discovery) return;
		filteredMods.forEach((m) => {
			if (!m.blocked) m.enabled = true;
		});
		await app.saveGrmlIni();
		await app.fetchState();
	}

	async function disableAll() {
		if (!app.discovery) return;
		filteredMods.forEach((m) => {
			m.enabled = false;
		});
		await app.saveGrmlIni();
		await app.fetchState();
	}

	async function reloadMods() {
		await app.fetchState();
		app.setStatus(t('mods.reloadedStatus'));
	}
</script>

<SplitLayout>
	{#snippet toolbar()}
		<TextInput
			bind:value={searchQuery}
			placeholder={t('mods.searchPlaceholder')}
		/>
		<Select bind:value={abiFilter} options={abiOptions} />
		<Select bind:value={versionFilter} options={versionOptions} />
	{/snippet}

	{#snippet banner()}
		{#if (app.discovery?.warnings || []).length > 0}
			<div class="warnings-banner">{app.discovery?.warnings.join(' | ')}</div>
		{/if}
	{/snippet}

	{#snippet list()}
		{#each filteredMods as mod (mod.id)}
			{@const supportedVersions = (mod.supportedGameVersions || []).filter(Boolean)}
			{@const hasBadVersion = Boolean(mod.gameVersionMismatch) || supportedVersions.length === 0}
			{@const displayName =
				(mod.displayName && mod.displayName.trim()) || (mod.name && mod.name.trim()) || mod.id}
			{@const subParts = [
				mod.author && mod.author !== 'Unknown' ? mod.author : '',
				mod.version && mod.version !== 'unversioned' ? `v${mod.version}` : '',
				mod.abi ? `ABI ${mod.abi}` : '',
				mod.workshopId ? t('mods.workshopLabel', { id: mod.workshopId }) : t('common.local')
			].filter(Boolean)}

			<!-- svelte-ignore a11y_click_events_have_key_events -->
			<!-- svelte-ignore a11y_no_static_element_interactions -->
			<div
				class="mod-row"
				class:selected={mod.id === app.selectedModId}
				class:disabled={!mod.enabled}
				onclick={() => (app.selectedModId = mod.id)}
			>
				<ToggleSwitch
					checked={!mod.blocked && mod.enabled}
					disabled={mod.blocked}
					title={mod.blocked ? mod.warning || t('mods.blocked') : ''}
					onchange={(c) => toggleMod(mod, c)}
				/>

				{#if mod.imagePath}
					<img
						class="mod-thumb"
						src="/api/mod-image?path={encodeURIComponent(mod.imagePath)}"
						alt=""
					/>
				{:else}
					<div class="mod-thumb-fallback">{displayName.slice(0, 2).toUpperCase()}</div>
				{/if}

				<div class="mod-main">
					<div class="mod-name" title={displayName} use:marquee={displayName}>
						<span>{displayName}</span>
					</div>
					<div class="mod-sub">{subParts.join(' · ')}</div>
				</div>

				<div class="mod-badges">
					{#if mod.blocked || mod.warning}
						<Badge variant="warn" title={mod.warning || t('mods.dependencyWarning')}>
							{mod.blocked ? t('mods.builtIntoGrml') : t('mods.warningBadge')}
						</Badge>
					{/if}
					{#if mod.offsetCompatibility === 'degraded'}
						<Badge
							variant="grml"
							title={`Missing optional offset(s): ${(mod.missingOptionalOffsets || []).join(', ')}`}
						>
							Degraded
						</Badge>
					{:else if mod.offsetCompatibility === 'needs_update'}
						<Badge
							variant="warn"
							title={`Missing required offset(s): ${(mod.missingRequiredOffsets || []).join(', ')}`}
						>
							Needs Update
						</Badge>
					{/if}
					{#if hasBadVersion}
						<Badge
							variant="warn"
							title={supportedVersions.length === 0
								? t('mods.noSupportedVersionsTip', { gameVersion: app.discovery?.gameVersion || t('common.unknown') })
								: t('mods.versionMismatchTip', { versions: supportedVersions.join(', '), gameVersion: app.discovery?.gameVersion ?? '' })}
						>
							{t('mods.versionBadge')}
						</Badge>
					{/if}
				</div>

				{#if mod.enabled && !mod.blocked}
					<div class="mod-order">
						{#if mod.loadOrder > 0}
							{#if editingId === mod.id}
								<input
									class="mod-rank-input"
									type="number"
									min={1}
									max={enabledCount}
									value={editValue}
									use:focusOrderInput
									onclick={(e) => e.stopPropagation()}
									oninput={(e) => (editValue = (e.currentTarget as HTMLInputElement).value)}
									onkeydown={(e) => {
										if (e.key === 'Enter') {
											e.preventDefault();
											commitOrder(mod.id);
										} else if (e.key === 'Escape') {
											editingId = null;
										}
									}}
									onblur={() => commitOrder(mod.id)}
								/>
							{:else}
								<span
									class="mod-rank"
									class:constrained={constrainedReasons.has(mod.id)}
									title={orderTip(mod)}
									role="button"
									tabindex={0}
									onclick={(e) => { e.stopPropagation(); startEdit(mod); }}
									onkeydown={(e) => {
										if (e.key === 'Enter' || e.key === ' ') {
											e.preventDefault();
											startEdit(mod);
										}
									}}
								>
									#{mod.loadOrder}{#if constrainedReasons.has(mod.id)} ⚠{/if}
								</span>
							{/if}
						{/if}
						<div class="mod-order-btns">
							<Button
								size="sm"
								disabled={hasActiveFilter || (enabledIndex.get(mod.id) ?? 0) === 0}
								title={hasActiveFilter ? t('loadOrder.clearFiltersTip') : t('loadOrder.moveUp')}
								onclick={(e) => { e.stopPropagation(); moveMod(mod.id, -1); }}
							>↑</Button>
							<Button
								size="sm"
								disabled={hasActiveFilter || (enabledIndex.get(mod.id) ?? 0) >= enabledCount - 1}
								title={hasActiveFilter ? t('loadOrder.clearFiltersTip') : t('loadOrder.moveDown')}
								onclick={(e) => { e.stopPropagation(); moveMod(mod.id, 1); }}
							>↓</Button>
						</div>
					</div>
				{/if}
			</div>
		{/each}
	{/snippet}

	{#snippet footer()}
		<Button size="sm" onclick={enableAll}>{t('mods.enableAll')}</Button>
		<Button size="sm" onclick={disableAll}>{t('mods.disableAll')}</Button>
		<Button size="sm" onclick={() => app.resetLoadOrder()} title={t('loadOrder.resetTip')}>
			{t('loadOrder.reset')}
		</Button>
		<div style="margin-left:auto;">
			<Button size="sm" onclick={reloadMods}>{t('mods.reloadBtn')}</Button>
		</div>
	{/snippet}

	{#snippet inspector()}
		<ModInspector mod={selectedMod} />
	{/snippet}
</SplitLayout>
