<script lang="ts">
	import { onMount } from 'svelte';
	import { app } from '$lib/stores/app.svelte';
	import { t } from '$lib/i18n/index.svelte';
	import { openExternalUrl, openFolder } from '$lib/utils';
	import { Badge, Button, PanelCard, SectionHeader, ToggleSwitch, TextInput } from '$lib/components/ui';
	import type { VfsPack, VfsPackFile } from '$lib/stores/app.svelte';

	interface TreeNode {
		name: string;
		path: string;
		isFile: boolean;
		key?: string;
		origin?: string;
		enabled: boolean;
		size: number;
		total: number;
		enabledCount: number;
		children: TreeNode[];
	}

	let expandedPacks = $state<Set<string>>(new Set());
	let expandedFolders = $state<Set<string>>(new Set());
	let searches = $state<Record<string, string>>({});

	// The Media VFS index is scanned on a background thread; fetch it here and
	// poll until it is ready (the plugin page never waits on this). Always do one
	// fetch on mount so a stale "empty" placeholder is replaced even if vfsReady
	// was already true.
	onMount(() => {
		let timer: ReturnType<typeof setTimeout> | null = null;
		let first = true;
		const tick = async () => {
			if (first || !app.vfsReady) {
				await app.fetchVfs();
				first = false;
			}
			timer = setTimeout(tick, 1000);
		};
		tick();
		return () => {
			if (timer) clearTimeout(timer);
		};
	});

	const conflictKeys = $derived(
		new Set((app.vfs.conflicts || []).map((c) => c.relativePath.toLowerCase()))
	);

	const trees = $derived.by(() => {
		const m = new Map<string, TreeNode[]>();
		for (const p of app.vfs.packs) m.set(p.id, buildTree(p.files || []));
		return m;
	});

	function movePack(idx: number, delta: number) {
		const target = idx + delta;
		if (target < 0 || target >= app.vfs.packs.length) return;
		const [moved] = app.vfs.packs.splice(idx, 1);
		app.vfs.packs.splice(target, 0, moved);
		app.saveVfsConfig();
	}

	async function reloadPacks() {
		await app.fetchState();
		app.setStatus(t('overrides.reloadedStatus'));
	}

	function fmtSize(b: number): string {
		if (!b || b < 0) return '0 B';
		const units = ['B', 'KB', 'MB', 'GB'];
		const i = Math.min(units.length - 1, Math.floor(Math.log(b) / Math.log(1024)));
		const v = b / Math.pow(1024, i);
		return `${v.toFixed(i ? 1 : 0)} ${units[i]}`;
	}

	function buildTree(files: VfsPackFile[]): TreeNode[] {
		const roots: TreeNode[] = [];
		const dirMap = new Map<string, TreeNode>();
		const seenOrigins = new Set<string>();
		for (const f of files) {
			// Guard against duplicate source paths (defensive; never emit two
			// nodes with the same origin/path). Files from different media_soviet/
			// folders have distinct origins and are all kept.
			if (f.origin && seenOrigins.has(f.origin)) continue;
			if (f.origin) seenOrigins.add(f.origin);
			const parts = f.display.split(/[\\/]+/).filter(Boolean);
			let level = roots;
			let curPath = '';
			for (let i = 0; i < parts.length; i++) {
				const part = parts[i];
				curPath = curPath ? `${curPath}\\${part}` : part;
				const isFile = i === parts.length - 1;
				if (isFile) {
					level.push({
						name: part,
						path: curPath,
						isFile: true,
						key: f.key,
						origin: f.origin,
						enabled: f.enabled,
						size: f.size,
						total: 1,
						enabledCount: f.enabled ? 1 : 0,
						children: []
					});
				} else {
					let node = dirMap.get(curPath);
					if (!node) {
						node = {
							name: part,
							path: curPath,
							isFile: false,
							enabled: true,
							size: 0,
							total: 0,
							enabledCount: 0,
							children: []
						};
						dirMap.set(curPath, node);
						level.push(node);
					}
					level = node.children;
				}
			}
		}
		const agg = (n: TreeNode): void => {
			if (n.isFile) return;
			let total = 0;
			let en = 0;
			let size = 0;
			for (const c of n.children) {
				agg(c);
				total += c.total;
				en += c.enabledCount;
				size += c.size;
			}
			n.total = total;
			n.enabledCount = en;
			n.size = size;
			n.enabled = total > 0 && en === total;
		};
		const sortLvl = (l: TreeNode[]): void => {
			l.sort((a, b) =>
				a.isFile !== b.isFile ? (a.isFile ? 1 : -1) : a.name.localeCompare(b.name)
			);
			for (const n of l) if (!n.isFile) sortLvl(n.children);
		};
		for (const r of roots) agg(r);
		sortLvl(roots);
		return roots;
	}

	function triState(n: TreeNode): 'all' | 'some' | 'none' {
		if (n.total === 0 || n.enabledCount === n.total) return n.total === 0 ? 'none' : 'all';
		if (n.enabledCount === 0) return 'none';
		return 'some';
	}

	function collectKeys(n: TreeNode, out: string[]): void {
		if (n.isFile) {
			if (n.origin) out.push(n.origin);
			return;
		}
		for (const c of n.children) collectKeys(c, out);
	}

	function folderKey(packId: string, path: string): string {
		return `${packId}::${path}`;
	}

	function togglePack(id: string) {
		const s = new Set(expandedPacks);
		s.has(id) ? s.delete(id) : s.add(id);
		expandedPacks = s;
	}

	function toggleFolder(packId: string, path: string) {
		const k = folderKey(packId, path);
		const s = new Set(expandedFolders);
		s.has(k) ? s.delete(k) : s.add(k);
		expandedFolders = s;
	}

	function setPackFolders(packId: string, expand: boolean) {
		const s = new Set(expandedFolders);
		const walk = (nodes: TreeNode[]) => {
			for (const n of nodes) {
				if (n.isFile) continue;
				const k = folderKey(packId, n.path);
				expand ? s.add(k) : s.delete(k);
				walk(n.children);
			}
		};
		walk(trees.get(packId) || []);
		expandedFolders = s;
	}

	function toggleFolderNode(packId: string, node: TreeNode) {
		const keys: string[] = [];
		collectKeys(node, keys);
		const target = node.enabledCount !== node.total;
		app.setVfsFilesEnabled(packId, keys, target);
	}

	function setPackAll(pack: VfsPack, enabled: boolean) {
		const keys = (pack.files || []).map((f) => f.origin);
		app.setVfsFilesEnabled(pack.id, keys, enabled);
	}

	function filterFiles(pack: VfsPack, q: string): VfsPackFile[] {
		const files = pack.files || [];
		if (!q) return files;
		const needle = q.toLowerCase();
		return files.filter(
			(f) => f.display.toLowerCase().includes(needle) || f.key.toLowerCase().includes(needle)
		);
	}

	function setSearch(packId: string, value: string) {
		searches = { ...searches, [packId]: value };
	}
</script>

<div class="panel">
	<div class="ov-hdr">
		<h2 style="margin:0;">{t('overrides.title')}</h2>
		<div class="ov-hdr-actions">
			<Badge>
				{t('overrides.summaryBadge', {
					packs: app.vfs.packs.length,
					files: app.vfs.indexedFiles,
					conflicts: app.vfs.conflictCount
				})}
			</Badge>
			<Button size="sm" onclick={(e) => { e.stopPropagation(); openExternalUrl('https://github.com/ZydraHydra/GloriousRepublicModLoader/blob/main/docs/ASSET_OVERRIDES.md'); }}>Layout guide ↗</Button>
			<Button size="sm" onclick={reloadPacks}>{t('overrides.reloadPacks')}</Button>
		</div>
	</div>
	<p class="muted" style="margin:6px 0 14px 0;">
		{@html t('overrides.description')}
	</p>

	<SectionHeader title={t('overrides.packsSection')} />
	{#if !app.vfsReady}
		<PanelCard>
			<span class="muted">{t('common.checking')}</span>
		</PanelCard>
	{:else if app.vfs.packs.length === 0}
		<PanelCard>
			<span class="muted">
				{@html t('overrides.noPacks')}
			</span>
		</PanelCard>
	{:else}
		<div class="playlists-list" style="margin-bottom:16px;">
			{#each app.vfs.packs as pk, idx (pk.id)}
				{@const wsId = pk.id.startsWith('ws:') ? pk.id.slice(3) : ''}
				{@const expanded = expandedPacks.has(pk.id)}
				{@const files = pk.files || []}
				{@const enabledCount = files.reduce((a, f) => a + (f.enabled ? 1 : 0), 0)}
				{@const q = (searches[pk.id] || '').trim()}
				<div class="ov-pack-card" class:open={expanded}>
					<!-- svelte-ignore a11y_click_events_have_key_events -->
					<!-- svelte-ignore a11y_no_static_element_interactions -->
					<div
						class="ov-pack-row"
						role="button"
						tabindex="0"
						aria-expanded={expanded}
						onclick={() => togglePack(pk.id)}
						onkeydown={(e) => {
							if (e.key === 'Enter' || e.key === ' ') {
								e.preventDefault();
								togglePack(pk.id);
							}
						}}
					>
						<div class="ov-pack-left">
							<ToggleSwitch
								checked={pk.enabled}
								onchange={(checked) => app.setPackEnabled(pk.id, checked)}
							/>
							<div class="ov-pack-body">
								<div class="ov-pack-title">
									<strong>#{idx + 1} {pk.displayName}</strong>
									<Badge variant={pk.source === 'Workshop' ? 'rml' : 'grml'}>{pk.source}</Badge>
									{#if pk.conflictCount > 0}
										<Badge variant="warn">{t('overrides.packConflicts', { count: pk.conflictCount })}</Badge>
									{/if}
								</div>
								<div class="ov-pack-meta">
									<code>{pk.id}</code> · {t('overrides.packFiles', { indexed: pk.indexedFiles, total: pk.totalFiles })}
									{#if files.length > 0}
										· {t('overrides.filesEnabled', { enabled: enabledCount, total: files.length })}
									{/if}
									{#if pk.rootDir || pk.zipPath}
										· <button
											type="button"
											class="insp-link-chip"
											style="background:none;border-top:none;border-left:none;border-right:none;padding:0;cursor:pointer;"
											onclick={(e) => {
												e.stopPropagation();
												openFolder(pk.rootDir || pk.zipPath || '');
											}}
										>
											{t('common.openFolder')}
										</button>
									{/if}
									{#if wsId}
										· <button
											type="button"
											class="insp-link-url ov-link"
											onclick={(e) => {
												e.stopPropagation();
												openExternalUrl(`https://steamcommunity.com/sharedfiles/filedetails/?id=${encodeURIComponent(wsId)}`);
											}}
										>
											{t('overrides.workshopLink')}
										</button>
									{/if}
								</div>
							</div>
						</div>
						<div class="ov-pack-actions">
							<Button size="sm" disabled={idx === 0} onclick={(e) => { e.stopPropagation(); movePack(idx, -1); }}>▲</Button>
							<Button size="sm" disabled={idx + 1 >= app.vfs.packs.length} onclick={(e) => { e.stopPropagation(); movePack(idx, 1); }}>▼</Button>
						</div>
					</div>

					{#if expanded}
						<div class="ov-files">
							<div class="ov-files-toolbar">
								<TextInput
									value={searches[pk.id] || ''}
									placeholder={t('overrides.searchFiles')}
									oninput={(v) => setSearch(pk.id, v)}
								/>
								<div class="ov-files-toolbar-btns">
									<Button size="sm" onclick={() => setPackAll(pk, true)}>{t('overrides.selectAll')}</Button>
									<Button size="sm" onclick={() => setPackAll(pk, false)}>{t('overrides.selectNone')}</Button>
									<Button size="sm" onclick={() => setPackFolders(pk.id, true)}>{t('overrides.expandAll')}</Button>
									<Button size="sm" onclick={() => setPackFolders(pk.id, false)}>{t('overrides.collapseAll')}</Button>
								</div>
							</div>

							{#if files.length === 0}
								<div class="ov-empty">{t('overrides.noFiles')}</div>
							{:else if q}
								{@const filtered = filterFiles(pk, q)}
								{#if filtered.length === 0}
									<div class="ov-empty">{t('overrides.noMatchingFiles')}</div>
								{:else}
									<div class="ov-tree">
										{#each filtered as f (f.origin)}
											<div class="ov-file-row">
												<span class="ov-caret-space"></span>
												{@render box(f.enabled ? 'all' : 'none', () => app.setVfsFileEnabled(pk.id, f.origin, !f.enabled))}
												<span class="ov-file-name" title={f.display}>{f.display}</span>
												{#if conflictKeys.has(f.key.toLowerCase())}
													<span class="ov-conflict-dot" title={t('overrides.fileConflict')}>●</span>
												{/if}
												<span class="ov-file-size">{fmtSize(f.size)}</span>
											</div>
										{/each}
									</div>
								{/if}
							{:else}
								<div class="ov-tree">
									{#each trees.get(pk.id) || [] as node (node.path)}
										{@render renderNode(node, pk.id, 0)}
									{/each}
								</div>
							{/if}
						</div>
					{/if}
				</div>
			{/each}
		</div>
	{/if}

	<SectionHeader title={t('overrides.conflictsSection')}>
		{#snippet actions()}
			{#if (app.vfs.conflicts || []).length > 0}
				<Badge variant="warn">{(app.vfs.conflicts || []).length}</Badge>
			{/if}
		{/snippet}
	</SectionHeader>
	{#if (app.vfs.conflicts || []).length === 0}
		<PanelCard>
			<div class="ov-conflict-empty">
				<span class="ov-conflict-empty-icon">✓</span>
				<span class="muted">{t('overrides.noConflicts')}</span>
			</div>
		</PanelCard>
	{:else}
		<div class="ov-conflict-list">
			{#each app.vfs.conflicts as c (c.relativePath)}
				<div class="ov-conflict-card">
					<span class="ov-conflict-icon">⚠</span>
					<code class="ov-conflict-path" title={c.relativePath}>{c.relativePath}</code>
					<div class="ov-conflict-meta">
						<span class="ov-conflict-label">{t('overrides.winner')}</span>
						<Badge variant="ready">{c.winningPack}</Badge>
						<span class="ov-conflict-label">{t('overrides.overridden')}</span>
						<span class="ov-conflict-packs">
							{#each c.overriddenPacks || [] as p, j (j)}
								<span class="ov-chip">{p}</span>
							{/each}
						</span>
					</div>
				</div>
			{/each}
		</div>
	{/if}
</div>

{#snippet box(state: 'all' | 'some' | 'none', onclick: () => void)}
	<button
		type="button"
		class="ov-cbx {state}"
		{onclick}
		role="checkbox"
		aria-checked={state === 'all' ? 'true' : state === 'some' ? 'mixed' : 'false'}
	>
		{#if state === 'all'}✓{:else if state === 'some'}−{/if}
	</button>
{/snippet}

{#snippet renderNode(node: TreeNode, packId: string, depth: number)}
	<div class="ov-node">
		<div class="ov-file-row" style="padding-left:{depth * 16}px;">
			{#if node.isFile}
				<span class="ov-caret-space"></span>
				{@render box(node.enabled ? 'all' : 'none', () => app.setVfsFileEnabled(packId, node.origin!, !node.enabled))}
				<span class="ov-file-name" title={node.name}>{node.name}</span>
				{#if node.key && conflictKeys.has(node.key.toLowerCase())}
					<span class="ov-conflict-dot" title={t('overrides.fileConflict')}>●</span>
				{/if}
				<span class="ov-file-size">{fmtSize(node.size)}</span>
			{:else}
				<button
					type="button"
					class="ov-folder-caret"
					aria-expanded={expandedFolders.has(folderKey(packId, node.path))}
					onclick={() => toggleFolder(packId, node.path)}
				>
					{expandedFolders.has(folderKey(packId, node.path)) ? '▾' : '▸'}
				</button>
				{@render box(triState(node), () => toggleFolderNode(packId, node))}
				<span class="ov-folder-name" title={node.name}>{node.name}</span>
				<span class="ov-file-size">{node.enabledCount}/{node.total}</span>
			{/if}
		</div>
		{#if !node.isFile && expandedFolders.has(folderKey(packId, node.path))}
			{#each node.children as child (child.path)}
				{@render renderNode(child, packId, depth + 1)}
			{/each}
		{/if}
	</div>
{/snippet}

<style>
	.ov-hdr {
		display: flex;
		align-items: center;
		justify-content: space-between;
		gap: 12px;
		flex-wrap: wrap;
	}
	.ov-hdr-actions {
		display: flex;
		align-items: center;
		gap: 8px;
	}
	.ov-pack-card {
		background: var(--panel);
		border: 1px solid var(--border);
		border-radius: 6px;
		overflow: hidden;
		transition: border-color 0.15s ease, box-shadow 0.15s ease;
	}
	.ov-pack-card:hover {
		border-color: var(--border-strong);
	}
	.ov-pack-card.open {
		border-color: var(--gold);
		box-shadow: inset 0 0 0 1px rgba(212, 168, 83, 0.18);
	}
	.ov-pack-row {
		display: flex;
		align-items: center;
		justify-content: space-between;
		gap: 12px;
		padding: 12px 14px;
		cursor: pointer;
		user-select: none;
		transition: background 0.12s ease;
	}
	.ov-pack-row:hover {
		background: rgba(255, 255, 255, 0.04);
	}
	.ov-pack-row:focus-visible {
		outline: 2px solid var(--gold-bright);
		outline-offset: -2px;
	}
	.ov-pack-left {
		display: flex;
		align-items: center;
		gap: 12px;
		min-width: 0;
		flex: 1 1 auto;
	}
	.ov-pack-body {
		min-width: 0;
	}
	.ov-pack-title {
		display: flex;
		align-items: center;
		gap: 7px;
		flex-wrap: wrap;
	}
	.ov-pack-meta {
		font-size: 11px;
		color: var(--muted);
		margin-top: 3px;
		line-height: 1.4;
	}
	.ov-link {
		background: none;
		border: none;
		padding: 0;
		font: inherit;
	}
	.ov-pack-actions {
		display: flex;
		gap: 6px;
		flex-shrink: 0;
	}
	.ov-files {
		border-top: 1px solid var(--border);
		padding: 12px 14px 14px;
		background: rgba(0, 0, 0, 0.14);
	}
	.ov-files-toolbar {
		display: flex;
		align-items: center;
		gap: 10px;
		flex-wrap: wrap;
		margin-bottom: 10px;
	}
	.ov-files-toolbar-btns {
		display: flex;
		gap: 6px;
		flex-wrap: wrap;
	}
	.ov-tree {
		display: flex;
		flex-direction: column;
		gap: 1px;
		max-height: 340px;
		overflow: auto;
		border: 1px solid var(--border);
		border-radius: 6px;
		background: #0f1114;
		padding: 4px;
	}
	.ov-file-row {
		display: flex;
		align-items: center;
		gap: 8px;
		padding: 4px 6px;
		border-radius: 4px;
		min-width: 0;
		transition: background 0.1s ease;
	}
	.ov-file-row:hover {
		background: rgba(255, 255, 255, 0.05);
	}
	.ov-file-row:focus-within {
		background: rgba(212, 168, 83, 0.1);
	}
	.ov-file-name {
		flex: 1 1 auto;
		min-width: 0;
		overflow: hidden;
		text-overflow: ellipsis;
		white-space: nowrap;
		font-size: 12px;
		color: var(--text);
	}
	.ov-folder-name {
		flex: 1 1 auto;
		min-width: 0;
		overflow: hidden;
		text-overflow: ellipsis;
		white-space: nowrap;
		font-size: 12px;
		font-weight: 600;
		color: var(--text);
	}
	.ov-file-size {
		flex: 0 0 auto;
		font-size: 11px;
		color: var(--muted);
		font-variant-numeric: tabular-nums;
	}
	.ov-folder-caret {
		background: none;
		border: none;
		color: var(--muted);
		cursor: pointer;
		padding: 0;
		font-size: 11px;
		line-height: 1;
		width: 14px;
		flex: 0 0 auto;
		display: inline-flex;
		align-items: center;
		justify-content: center;
		border-radius: 3px;
		transition: color 0.1s ease, background 0.1s ease;
	}
	.ov-folder-caret:hover {
		color: var(--text);
		background: rgba(255, 255, 255, 0.08);
	}
	.ov-caret-space {
		width: 14px;
		flex: 0 0 auto;
	}
	.ov-conflict-dot {
		color: var(--warn);
		font-size: 10px;
		flex: 0 0 auto;
	}
	.ov-empty {
		color: var(--muted);
		font-size: 12px;
		padding: 14px 6px;
		text-align: center;
	}
	.ov-cbx {
		flex: 0 0 auto;
		width: 16px;
		height: 16px;
		padding: 0;
		border: 1px solid var(--border-strong);
		border-radius: 3px;
		background: #0f1114;
		color: #0f1114;
		font-size: 11px;
		font-weight: 700;
		line-height: 1;
		display: inline-flex;
		align-items: center;
		justify-content: center;
		cursor: pointer;
		transition: border-color 0.12s ease, background 0.12s ease;
	}
	.ov-cbx.all,
	.ov-cbx.some {
		background: var(--gold);
		border-color: var(--gold);
	}
	.ov-cbx:hover {
		border-color: var(--gold);
	}
	.ov-cbx:focus-visible,
	.ov-folder-caret:focus-visible {
		outline: 2px solid var(--gold-bright);
		outline-offset: 1px;
	}

	/* File Conflict Inspector */
	.ov-conflict-empty {
		display: flex;
		align-items: center;
		justify-content: center;
		gap: 8px;
		padding: 6px 0;
	}
	.ov-conflict-empty-icon {
		color: var(--ready, #69b864);
		font-weight: 700;
	}
	.ov-conflict-list {
		display: flex;
		flex-direction: column;
		gap: 6px;
		max-height: 340px;
		overflow: auto;
		padding: 2px;
	}
	.ov-conflict-card {
		display: flex;
		align-items: center;
		gap: 8px;
		flex-wrap: wrap;
		background: var(--panel);
		border: 1px solid var(--border);
		border-radius: 6px;
		padding: 6px 12px;
		transition: border-color 0.15s ease, background 0.15s ease;
	}
	.ov-conflict-card:hover {
		border-color: var(--border-strong);
		background: var(--panel-alt);
	}
	.ov-conflict-icon {
		color: var(--warn);
		flex: 0 0 auto;
		font-size: 12px;
		line-height: 1;
	}
	.ov-conflict-path {
		flex: 1 1 200px;
		min-width: 0;
		font-family: var(--mono);
		font-size: 12px;
		color: var(--text);
		overflow: hidden;
		text-overflow: ellipsis;
		white-space: nowrap;
	}
	.ov-conflict-meta {
		display: flex;
		align-items: center;
		gap: 6px;
		flex-wrap: wrap;
		flex: 0 0 auto;
	}
	.ov-conflict-label {
		font-size: 10px;
		font-weight: 700;
		letter-spacing: 0.4px;
		text-transform: uppercase;
		color: var(--muted);
	}
	.ov-conflict-packs {
		display: flex;
		flex-wrap: wrap;
		gap: 4px;
	}
	.ov-chip {
		background: var(--panel-elev);
		border: 1px solid var(--border);
		color: var(--muted);
		border-radius: 999px;
		padding: 0 8px;
		font-size: 11px;
		line-height: 1.6;
		white-space: nowrap;
	}
</style>