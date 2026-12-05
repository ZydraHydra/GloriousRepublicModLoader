<script lang="ts">
	export interface DonutDatum {
		label: string;
		value: number;
		color: string;
	}

	interface Props {
		data: DonutDatum[];
		size?: number;
		thickness?: number;
		centerValue?: string;
		centerLabel?: string;
	}

	let { data, size = 132, thickness = 18, centerValue, centerLabel }: Props = $props();

	const total = $derived(data.reduce((sum, d) => sum + (Number.isFinite(d.value) ? Math.max(0, d.value) : 0), 0));

	const radius = $derived((size - thickness) / 2);
	const circ = $derived(2 * Math.PI * radius);
	const cx = $derived(size / 2);

	const segments = $derived.by(() => {
		if (total <= 0) return [];
		let offset = 0;
		return data
			.filter((d) => d.value > 0)
			.map((d) => {
				const frac = d.value / total;
				const len = frac * circ;
				const seg = { color: d.color, len, offset, frac };
				offset += len;
				return seg;
			});
	});
</script>

<div class="dn-wrap" style={`width:${size}px;height:${size}px`}>
	<svg width={size} height={size} viewBox={`0 0 ${size} ${size}`} role="img">
		<circle cx={cx} cy={cx} r={radius} fill="none" stroke="var(--panel-alt)" stroke-width={thickness} />
		<g transform={`rotate(-90 ${cx} ${cx})`}>
			{#each segments as seg, i (i)}
				<circle
					cx={cx}
					cy={cx}
					r={radius}
					fill="none"
					stroke={seg.color}
					stroke-width={thickness}
					stroke-dasharray={`${seg.len} ${circ - seg.len}`}
					stroke-dashoffset={-seg.offset}
				/>
			{/each}
		</g>
	</svg>
	<div class="dn-center">
		{#if centerValue}
			<div class="dn-val">{centerValue}</div>
		{/if}
		{#if centerLabel}
			<div class="dn-label">{centerLabel}</div>
		{/if}
	</div>
</div>

<style>
	.dn-wrap {
		position: relative;
		flex-shrink: 0;
	}
	svg {
		display: block;
	}
	.dn-center {
		position: absolute;
		inset: 0;
		display: flex;
		flex-direction: column;
		align-items: center;
		justify-content: center;
		text-align: center;
		pointer-events: none;
	}
	.dn-val {
		font-size: 17px;
		font-weight: 700;
		color: var(--gold-bright);
		font-variant-numeric: tabular-nums;
		line-height: 1.1;
	}
	.dn-label {
		font-size: 9px;
		color: var(--muted);
		text-transform: uppercase;
		letter-spacing: 0.4px;
		margin-top: 1px;
	}
</style>