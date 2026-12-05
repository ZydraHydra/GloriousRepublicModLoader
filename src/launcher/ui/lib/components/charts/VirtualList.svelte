<script lang="ts" generics="T">
	import type { Snippet } from 'svelte';

	interface Props {
		items: T[];
		rowHeight?: number;
		overscan?: number;
		/** Use as the scroll container height, e.g. "100%" or "480px". */
		height?: string;
		children: Snippet<[item: T, index: number]>;
	}

	let { items, rowHeight = 44, overscan = 6, height = '100%', children }: Props = $props();

	let scrollTop = $state(0);
	let viewportH = $state(400);

	const totalH = $derived(items.length * rowHeight);

	const startIdx = $derived(Math.max(0, Math.floor(scrollTop / rowHeight) - overscan));
	const endIdx = $derived(
		Math.min(items.length, Math.ceil((scrollTop + viewportH) / rowHeight) + overscan)
	);

	const visible = $derived(items.slice(startIdx, endIdx));
	const topPad = $derived(startIdx * rowHeight);

	function onScroll(ev: Event) {
		scrollTop = (ev.currentTarget as HTMLElement).scrollTop;
	}
</script>

<div class="vl" style={`height:${height};`} onscroll={onScroll} bind:clientHeight={viewportH}>
	<div class="vl-spacer" style={`height:${totalH}px;`}>
		<div class="vl-window" style={`transform:translateY(${topPad}px);`}>
			{#each visible as item, i (startIdx + i)}
				<div class="vl-row" style={`height:${rowHeight}px;`}>
					{@render children(item, startIdx + i)}
				</div>
			{/each}
		</div>
	</div>
</div>

<style>
	.vl {
		overflow-y: auto;
		overflow-x: hidden;
		position: relative;
		min-height: 0;
	}
	.vl-spacer {
		position: relative;
		width: 100%;
	}
	.vl-window {
		position: absolute;
		top: 0;
		left: 0;
		right: 0;
		will-change: transform;
	}
	.vl-row {
		box-sizing: border-box;
	}
</style>