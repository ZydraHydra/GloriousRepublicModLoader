---
layout: home

hero:
  name: Glorious Republic Mod Loader
  text: Native Mod Loader & SDK for WRSR
  tagline: "Manage Steam Workshop, local plugins, Media VFS overrides, Direct-to-Save, and in-game F9 mod settings for Workers & Resources: Soviet Republic."
  image:
    src: /screenshots/01_mods.png
    alt: GRML Launcher — Plugins
  actions:
    - theme: brand
      text: Get Started
      link: /guide/getting-started
    - theme: alt
      text: Compatible Mods
      link: /guide/compatible-mods
    - theme: alt
      text: Modder SDK
      link: /modders/plugin-sdk
    - theme: alt
      text: Downloads
      link: /guide/downloads

features:
  - title: 100% Backwards Compatible
    details: Loads *.grml.json, legacy *.rml.json, RML API v1, TesmioLoader API v3/v4, manifestless DLLs, and external overlay docking.
  - title: In-Game F9 Settings Hub
    details: SEH-sandboxed per-mod tabs, live hook telemetry (Calls/Frame + ms/Frame), and ring-buffer log viewer inside WRSR.
  - title: Declarative UI (.ui.yaml)
    details: Define sliders, toggles, dropdowns, and tooltips once — rendered identically in both the launcher and in-game F9.
  - title: Shared Multi-Version Offsets
    details: Declare required_offsets / optional_offsets in your manifest instead of shipping duplicate AOB scanners in every DLL.
  - title: Non-Destructive Media VFS
    details: Layer media_soviet/ and override/ folders or .zip packs with priority ordering and conflict inspection.
  - title: Save Inspector & CrashGuard
    details: Spot missing Workshop IDs in any save, launch Direct-to-Save with intro skip, and inspect post-crash attribution.

---

<script setup>
import ScreenshotGallery from './.vitepress/theme/components/ScreenshotGallery.vue'
</script>

## Screenshots

<ScreenshotGallery />
