<script lang="ts">
	interface Props {
		values: number[];
		color?: string;
		width?: number;
		height?: number;
		fill?: boolean;
	}

	let { values, color = 'var(--gold)', width = 120, height = 32, fill = true }: Props = $props();

	const geom = $derived.by(() => {
		const vals = values.filter((v) => Number.isFinite(v));
		if (vals.length === 0) return { line: '', area: '', has: false };
		const min = Math.min(...vals);
		const max = Math.max(...vals);
		const span = max - min || 1;
		const n = vals.length;
		const pad = 2;
		const w = width - pad * 2;
		const h = height - pad * 2;
		const pts = vals.map((v, i) => {
			const x = n === 1 ? pad + w / 2 : pad + (i / (n - 1)) * w;
			const y = pad + h - ((v - min) / span) * h;
			return [x, y] as const;
		});
		const line = pts.map((p, i) => `${i === 0 ? 'M' : 'L'}${p[0].toFixed(1)},${p[1].toFixed(1)}`).join(' ');
		const area = `${line} L${pts[pts.length - 1][0].toFixed(1)},${(height - pad).toFixed(1)} L${pts[0][0].toFixed(1)},${(height - pad).toFixed(1)} Z`;
		return { line, area, has: true };
	});
</script>

{#if geom.has}
	<svg
		viewBox={`0 0 ${width} ${height}`}
		preserveAspectRatio="none"
		style={`width:100%;height:${height}px;display:block;`}
		aria-hidden="true"
	>
		{#if fill}
			<path d={geom.area} fill={color} opacity="0.12" />
		{/if}
		<path d={geom.line} fill="none" stroke={color} stroke-width="1.5" stroke-linejoin="round" stroke-linecap="round" />
	</svg>
{/if}