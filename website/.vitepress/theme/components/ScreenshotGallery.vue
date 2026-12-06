<script setup lang="ts">
import { onMounted, onUnmounted, ref } from 'vue'
import { withBase } from 'vitepress'

type Shot = { src: string; alt: string; label: string }

const heroShot: Shot = {
  src: withBase('/screenshots/01_mods.png'),
  alt: 'GRML Launcher — Plugins',
  label: 'Plugins',
}

const shots: Shot[] = [
  { src: withBase('/screenshots/02_playlists.png'), alt: 'GRML Playlists', label: 'Playlists' },
  { src: withBase('/screenshots/03_overrides.png'), alt: 'GRML Game Assets', label: 'Game Assets' },
  {
    src: withBase('/screenshots/04_save_inspector_overview.png'),
    alt: 'GRML Save Inspector',
    label: 'Save Inspector',
  },
  { src: withBase('/screenshots/07_settings_launcher.png'), alt: 'GRML Settings', label: 'Settings' },
  {
    src: withBase('/screenshots/05_diagnostics.png'),
    alt: 'GRML Diagnostics & Logs',
    label: 'Diagnostics',
  },
  {
    src: withBase('/screenshots/09_ingame_overlay.jpg'),
    alt: 'GRML In-Game F9 Overlay',
    label: 'In-Game F9',
  },
]

const active = ref<Shot | null>(null)
const close = () => (active.value = null)
const onKey = (e: KeyboardEvent) => {
  if (e.key === 'Escape') close()
}

// The hero image is rendered by VitePress from frontmatter, so wire it up here
// to open the same lightbox as the thumbnails. Attach to the whole `.image`
// container because the decorative `.image-bg` blob overlays the screenshot.
let heroEl: HTMLElement | null = null
const onHeroClick = () => (active.value = heroShot)
const onHeroKey = (e: KeyboardEvent) => {
  if (e.key === 'Enter' || e.key === ' ') {
    e.preventDefault()
    active.value = heroShot
  }
}

onMounted(() => {
  window.addEventListener('keydown', onKey)
  heroEl = document.querySelector<HTMLElement>('.VPHero .image')
  if (heroEl) {
    heroEl.setAttribute('role', 'button')
    heroEl.setAttribute('tabindex', '0')
    heroEl.setAttribute('aria-label', 'View Plugins screenshot')
    heroEl.addEventListener('click', onHeroClick)
    heroEl.addEventListener('keydown', onHeroKey)
  }
})

onUnmounted(() => {
  window.removeEventListener('keydown', onKey)
  if (heroEl) {
    heroEl.removeEventListener('click', onHeroClick)
    heroEl.removeEventListener('keydown', onHeroKey)
  }
})
</script>

<template>
  <div class="grml-shots">
    <button
      v-for="(s, i) in shots"
      :key="s.src"
      type="button"
      class="grml-shot"
      :aria-label="`View ${s.label} screenshot`"
      @click="active = s"
    >
      <img :src="s.src" :alt="s.alt" loading="lazy" />
      <span class="grml-shot-label">{{ s.label }}</span>
    </button>
  </div>

  <Teleport to="body">
    <div v-if="active" class="grml-lightbox" @click="close">
      <button class="grml-lightbox-close" type="button" aria-label="Close" @click="close">×</button>
      <img class="grml-lightbox-img" :src="active.src" :alt="active.alt" @click.stop />
    </div>
  </Teleport>
</template>

<style scoped>
.grml-shots {
  display: grid;
  grid-template-columns: repeat(3, 1fr);
  gap: 1rem;
  margin-top: 1.25rem;
}

.grml-shot {
  display: flex;
  flex-direction: column;
  padding: 0;
  border: 1px solid var(--vp-c-divider);
  border-radius: 10px;
  overflow: hidden;
  background: var(--vp-c-bg-soft);
  cursor: zoom-in;
  transition: transform 0.15s ease, border-color 0.15s ease, box-shadow 0.15s ease;
}

.grml-shot:hover,
.grml-shot:focus-visible {
  transform: translateY(-2px);
  border-color: var(--vp-c-brand-1);
  box-shadow: 0 10px 28px rgba(0, 0, 0, 0.35);
}

.grml-shot img {
  width: 100%;
  height: auto;
  display: block;
}

.grml-shot-label {
  padding: 0.5rem 0.75rem;
  font-size: 0.85rem;
  font-weight: 600;
  color: var(--vp-c-text-2);
  text-align: left;
}

.grml-lightbox {
  position: fixed;
  inset: 0;
  z-index: 9999;
  display: flex;
  align-items: center;
  justify-content: center;
  padding: 24px;
  background: rgba(8, 9, 12, 0.82);
  backdrop-filter: blur(6px);
  cursor: zoom-out;
}

.grml-lightbox-img {
  max-width: 92vw;
  max-height: 90vh;
  border-radius: 10px;
  border: 1px solid var(--vp-c-divider);
  box-shadow: 0 24px 60px rgba(0, 0, 0, 0.6);
  cursor: default;
}

.grml-lightbox-close {
  position: fixed;
  top: 20px;
  right: 24px;
  width: 40px;
  height: 40px;
  font-size: 26px;
  line-height: 1;
  color: #f3eee2;
  background: rgba(30, 32, 38, 0.9);
  border: 1px solid var(--vp-c-divider);
  border-radius: 50%;
  cursor: pointer;
}

.grml-lightbox-close:hover {
  border-color: var(--vp-c-brand-1);
}

@media (max-width: 768px) {
  .grml-shots {
    grid-template-columns: repeat(2, 1fr);
  }
}

@media (max-width: 480px) {
  .grml-shots {
    grid-template-columns: 1fr;
  }
}
</style>