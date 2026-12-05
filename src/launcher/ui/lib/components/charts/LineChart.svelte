<script lang="ts">
	import { onMount } from 'svelte';

	export interface LineSeries {
		label: string;
		color: string;
		values: number[];
	}

	interface Props {
		series: LineSeries[];
		labels?: string[];
		height?: number;
		formatValue?: (v: number) => string;
	}

	let { series, labels = [], height = 220, formatValue }: Props = $props();

	const W = 640;
	const H = $derived(height);
	const padL = 46;
	const padR = 12;
	const padT = 12;
	const padB = 22;

	let hoverIdx = $state<number>(-1);
	let svgEl: SVGSVGElement | undefined = $state();

	const plotW = $derived(W - padL - padR);
	const plotH = $derived(H - padT - padB);

	const count = $derived(series.reduce((m, s) => Math.max(m, s.values.length), 0));

	const bounds = $derived.by(() => {
		let min = Infinity;
		let max = -Infinity;
		for (const s of series) {
			for (const v of s.values) {
				if (!Number.isFinite(v)) continue;
				if (v < min) min = v;
				if (v > max) max = v;
			}
		}
		if (!Number.isFinite(min) || !Number.isFinite(max)) return { min: 0, max: 1 };
		if (min === max) {
			min -= 1;
			max += 1;
		}
		return { min, max };
	});

	function xAt(i: number): number {
		if (count <= 1) return padL + plotW / 2;
		return padL + (i / (count - 1)) * plotW;
	}
	function yAt(v: number): number {
		const { min, max } = bounds;
		return padT + plotH - ((v - min) / (max - min)) * plotH;
	}

	function pathFor(vals: number[]): string {
		let d = '';
		let started = false;
		for (let i = 0; i < vals.length; i++) {
			const v = vals[i];
			if (!Number.isFinite(v)) continue;
			d += `${started ? 'L' : 'M'}${xAt(i).toFixed(1)},${yAt(v).toFixed(1)} `;
			started = true;
		}
		return d.trim();
	}

	const yTicks = $derived.by(() => {
		const ticks: number[] = [];
		const { min, max } = bounds;
		for (let i = 0; i <= 4; i++) ticks.push(min + ((max - min) * i) / 4);
		return ticks;
	});

	function fmt(v: number): string {
		return formatValue ? formatValue(v) : String(Math.round(v * 100) / 100);
	}

	function onMove(ev: MouseEvent) {
		if (!svgEl || count === 0) return;
		const rect = svgEl.getBoundingClientRect();
		const x = ((ev.clientX - rect.left) / rect.width) * W;
		const rel = (x - padL) / plotW;
		let idx = Math.round(rel * (count - 1));
		if (idx < 0) idx = 0;
		if (idx > count - 1) idx = count - 1;
		hoverIdx = idx;
	}
	function onLeave() {
		hoverIdx = -1;
	}

	onMount(() => {
		hoverIdx = -1;
	});
</script>

<div class="lc-wrap">
	<svg
		bind:this={svgEl}
		viewBox={`0 0 ${W} ${H}`}
		preserveAspectRatio="none"
		role="img"
		onmousemove={onMove}
		onmouseleave={onLeave}
	>
		<!-- horizontal grid + y labels -->
		{#each yTicks as t (t)}
			<line x1={padL} x2={W - padR} y1={yAt(t)} y2={yAt(t)} class="lc-grid" />
			<text x={padL - 6} y={yAt(t) + 3} class="lc-label" text-anchor="end">{fmt(t)}</text>
		{/each}

		<!-- x labels (first / middle / last) -->
		{#if count > 1}
			<text x={xAt(0)} y={H - 6} class="lc-label" text-anchor="start">{labels[0] ?? ''}</text>
			<text x={xAt(Math.floor((count - 1) / 2))} y={H - 6} class="lc-label" text-anchor="middle"
				>{labels[Math.floor((count - 1) / 2)] ?? ''}</text
			>
			<text x={xAt(count - 1)} y={H - 6} class="lc-label" text-anchor="end">{labels[count - 1] ?? ''}</text>
		{/if}

		<!-- series -->
		{#each series as s (s.label)}
			<path d={pathFor(s.values)} fill="none" stroke={s.color} stroke-width="1.8" stroke-linejoin="round" stroke-linecap="round" />
		{/each}

		<!-- hover crosshair + dots -->
		{#if hoverIdx >= 0}
			<line x1={xAt(hoverIdx)} x2={xAt(hoverIdx)} y1={padT} y2={H - padB} class="lc-crosshair" />
			{#each series as s (s.label)}
				{#if Number.isFinite(s.values[hoverIdx])}
					<circle cx={xAt(hoverIdx)} cy={yAt(s.values[hoverIdx])} r="3" fill={s.color} stroke="var(--bg)" stroke-width="1" />
				{/if}
			{/each}
		{/if}
	</svg>

	{#if hoverIdx >= 0}
		<div class="lc-tip" style={`left:${(xAt(hoverIdx) / W) * 100}%`}>
			<div class="lc-tip-title">{labels[hoverIdx] ?? `#${hoverIdx}`}</div>
			{#each series as s (s.label)}
				<div class="lc-tip-row">
					<span class="lc-dot" style={`background:${s.color}`}></span>
					<span class="lc-tip-label">{s.label}</span>
					<span class="lc-tip-val">{Number.isFinite(s.values[hoverIdx]) ? fmt(s.values[hoverIdx]) : '—'}</span>
				</div>
			{/each}
		</div>
	{/if}
</div>

<style>
	.lc-wrap {
		position: relative;
		width: 100%;
	}
	svg {
		width: 100%;
		height: auto;
		display: block;
		overflow: visible;
	}
	.lc-grid {
		stroke: var(--border);
		stroke-width: 1;
		shape-rendering: crispEdges;
	}
	.lc-label {
		fill: var(--muted);
		font-size: 9px;
		font-family: var(--font);
	}
	.lc-crosshair {
		stroke: var(--border-strong);
		stroke-width: 1;
		stroke-dasharray: 2 2;
	}
	.lc-tip {
		position: absolute;
		top: 4px;
		transform: translateX(-50%);
		pointer-events: none;
		background: var(--panel-elev);
		border: 1px solid var(--border-strong);
		border-radius: 5px;
		padding: 5px 8px;
		font-size: 10px;
		box-shadow: 0 4px 14px rgba(0, 0, 0, 0.5);
		white-space: nowrap;
		max-width: 220px;
	}
	.lc-tip-title {
		color: var(--gold-bright);
		font-weight: 700;
		margin-bottom: 3px;
		font-size: 10px;
	}
	.lc-tip-row {
		display: flex;
		align-items: center;
		gap: 5px;
	}
	.lc-dot {
		width: 7px;
		height: 7px;
		border-radius: 50%;
		flex-shrink: 0;
	}
	.lc-tip-label {
		color: var(--muted);
	}
	.lc-tip-val {
		margin-left: auto;
		padding-left: 10px;
		color: var(--text);
		font-weight: 600;
		font-variant-numeric: tabular-nums;
	}
</style>