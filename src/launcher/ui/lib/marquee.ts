// Hover/selection marquee for single-line labels that are too long for their box.
//
// The wrap element (the one with text-overflow: ellipsis) gets `is-overflowing`
// plus two CSS variables while the child <span> is wider than the wrap:
//   --marquee-x    negative distance the text has to travel
//   --marquee-dur  duration for that distance at a constant speed
// app.css only plays the animation on :hover / .selected, so rest stays as-is.

const SPEED = 45; // px per second
const MIN_SHIFT = 4; // ignore sub-pixel / trivially short overflow

function measure(wrap: HTMLElement) {
	const text = wrap.firstElementChild as HTMLElement | null;
	if (!text) return;

	const shift = Math.max(0, text.scrollWidth - wrap.clientWidth);
	if (shift <= MIN_SHIFT) {
		wrap.classList.remove('is-overflowing');
		wrap.style.removeProperty('--marquee-x');
		wrap.style.removeProperty('--marquee-dur');
		return;
	}

	wrap.classList.add('is-overflowing');
	wrap.style.setProperty('--marquee-x', `-${shift}px`);
	wrap.style.setProperty('--marquee-dur', `${Math.max(3, shift / SPEED).toFixed(2)}s`);
}

export function marquee(wrap: HTMLElement, _text?: string) {
	measure(wrap);

	const ro = new ResizeObserver(() => measure(wrap));
	ro.observe(wrap);
	// The span too: its width changes with the text (locale switch, rename) even
	// when the wrap's own width does not.
	if (wrap.firstElementChild) ro.observe(wrap.firstElementChild);
	// Web fonts finishing late can change the measured width.
	document.fonts?.ready.then(() => measure(wrap)).catch(() => {});

	return {
		update(_next?: string) {
			measure(wrap);
		},
		destroy() {
			ro.disconnect();
		}
	};
}
