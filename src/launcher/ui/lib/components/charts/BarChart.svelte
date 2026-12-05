<script lang="ts">
	export interface BarDatum {
		label: string;
		value: number;
		color?: string;
	}

	interface Props {
		data: BarDatum[];
		formatValue?: (v: number) => string;
		emptyLabel?: string;
	}

	let { data, formatValue, emptyLabel = 'No data' }: Props = $props();

	const max = $derived(Math.max(1, ...data.map((d) => (Number.isFinite(d.value) ? Math.abs(d.value) : 0))));

	function fmt(v: number): string {
		return formatValue ? formatValue(v) : String(Math.round(v * 100) / 100);
	}
	function pct(v: number): number {
		return Math.min(100, (Math.abs(v) / max) * 100);
	}
</script>

{#if data.length === 0}
	<div class="bc-empty">{emptyLabel}</div>
{:else}
	<div class="bc-list">
		{#each data as d (d.label)}
			<div class="bc-row">
				<div class="bc-head">
					<span class="bc-label" title={d.label}>{d.label}</span>
					<span class="bc-val">{fmt(d.value)}</span>
				</div>
				<div class="bc-track">
					<div
						class="bc-fill"
						style={`width:${pct(d.value)}%;background:${d.color ?? 'var(--gold)'}`}
					></div>
				</div>
			</div>
		{/each}
	</div>
{/if}

<style>
	.bc-empty {
		color: var(--muted);
		font-size: 11px;
		padding: 8px 2px;
	}
	.bc-list {
		display: flex;
		flex-direction: column;
		gap: 7px;
	}
	.bc-row {
		min-width: 0;
	}
	.bc-head {
		display: flex;
		align-items: baseline;
		justify-content: space-between;
		gap: 8px;
		margin-bottom: 2px;
	}
	.bc-label {
		font-size: 11px;
		color: var(--text);
		overflow: hidden;
		text-overflow: ellipsis;
		white-space: nowrap;
	}
	.bc-val {
		font-size: 11px;
		font-weight: 600;
		color: var(--gold-bright);
		font-variant-numeric: tabular-nums;
		flex-shrink: 0;
	}
	.bc-track {
		height: 7px;
		border-radius: 4px;
		background: #0f1114;
		border: 1px solid var(--border);
		overflow: hidden;
	}
	.bc-fill {
		height: 100%;
		border-radius: 4px;
		transition: width 0.25s ease;
	}
</style>