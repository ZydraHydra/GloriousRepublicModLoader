import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'

const __dirname = path.dirname(fileURLToPath(import.meta.url))
const siteRoot = path.resolve(__dirname, '..')
const repoRoot = path.resolve(siteRoot, '..')

const GITHUB_BLOB_BASE = 'https://github.com/ZydraHydra/GloriousRepublicModLoader/blob/main'

function ensureDir(dir) {
  fs.mkdirSync(dir, { recursive: true })
}

function copyFile(src, dst) {
  ensureDir(path.dirname(dst))
  fs.copyFileSync(src, dst)
}

function copyDir(src, dst) {
  if (!fs.existsSync(src)) return
  ensureDir(dst)
  for (const entry of fs.readdirSync(src, { withFileTypes: true })) {
    const srcPath = path.join(src, entry.name)
    const dstPath = path.join(dst, entry.name)
    if (entry.isDirectory()) {
      copyDir(srcPath, dstPath)
    } else {
      fs.copyFileSync(srcPath, dstPath)
    }
  }
}

function rewriteDocLinks(content) {
  const docRouteMap = {
    'PLUGIN_SDK.md': '/modders/plugin-sdk',
    'DECLARATIVE_UI_SCHEMA.md': '/modders/declarative-ui',
    'HOOKING_AND_PERFORMANCE_RULES.md': '/modders/hooking-rules',
    'OFFSETS_AND_SIGNATURES.md': '/modders/offsets',
    'ASSET_OVERRIDES.md': '/modders/asset-overrides',
    'OFFSET_CATALOG.md': '/reference/offset-catalog',
    'ARCHITECTURE.md': '/reference/architecture',
    'MCP_SERVER.md': '/reference/mcp-server',
    'SAVE_INSPECTOR.md': '/reference/save-inspector',
    'TRANSLATING.md': '/guide/translating',
  }

  let out = content
  for (const [filename, route] of Object.entries(docRouteMap)) {
    out = out.replaceAll(`(${filename})`, `(${route})`)
    out = out.replaceAll(`(docs/${filename})`, `(${route})`)
  }

  out = out
    .replaceAll('(HOOK_CHAIN_DESIGN.md)', `(${GITHUB_BLOB_BASE}/docs/HOOK_CHAIN_DESIGN.md)`)
    .replaceAll('(config/grml_mods.json)', `(${GITHUB_BLOB_BASE}/config/grml_mods.json)`)
    .replaceAll('(scripts/scan_grml_mods.py)', `(${GITHUB_BLOB_BASE}/scripts/scan_grml_mods.py)`)
    .replaceAll('(include/grml_api.h)', `(${GITHUB_BLOB_BASE}/include/grml_api.h)`)
    .replaceAll('(docs/screenshots/', '(/screenshots/')

  return out
}

function syncMarkdown(srcRel, dstRel) {
  const srcPath = path.join(repoRoot, srcRel)
  const dstPath = path.join(siteRoot, dstRel)
  if (!fs.existsSync(srcPath)) {
    console.warn(`[sync-docs] Missing source file: ${srcRel}`)
    return
  }
  ensureDir(path.dirname(dstPath))
  const raw = fs.readFileSync(srcPath, 'utf8')
  fs.writeFileSync(dstPath, rewriteDocLinks(raw), 'utf8')
}

function writePage(dstRel, content) {
  const dstPath = path.join(siteRoot, dstRel)
  ensureDir(path.dirname(dstPath))
  fs.writeFileSync(dstPath, content, 'utf8')
}

// 1. Sync public assets
copyFile(path.join(repoRoot, 'src/launcher/ui/static/logo.png'), path.join(siteRoot, 'public/logo.png'))
if (fs.existsSync(path.join(repoRoot, 'docs/github-social-preview.png'))) {
  copyFile(path.join(repoRoot, 'docs/github-social-preview.png'), path.join(siteRoot, 'public/social-preview.png'))
}
copyDir(path.join(repoRoot, 'docs/screenshots'), path.join(siteRoot, 'public/screenshots'))

// 2. Sync existing documentation pages
syncMarkdown('COMPATIBLE_MODS.md', 'guide/compatible-mods.md')
syncMarkdown('docs/TRANSLATING.md', 'guide/translating.md')

syncMarkdown('docs/PLUGIN_SDK.md', 'modders/plugin-sdk.md')
syncMarkdown('docs/DECLARATIVE_UI_SCHEMA.md', 'modders/declarative-ui.md')
syncMarkdown('docs/HOOKING_AND_PERFORMANCE_RULES.md', 'modders/hooking-rules.md')
syncMarkdown('docs/OFFSETS_AND_SIGNATURES.md', 'modders/offsets.md')
syncMarkdown('docs/ASSET_OVERRIDES.md', 'modders/asset-overrides.md')

syncMarkdown('docs/ARCHITECTURE.md', 'reference/architecture.md')
syncMarkdown('docs/OFFSET_CATALOG.md', 'reference/offset-catalog.md')
syncMarkdown('docs/MCP_SERVER.md', 'reference/mcp-server.md')
syncMarkdown('docs/SAVE_INSPECTOR.md', 'reference/save-inspector.md')

// 3. Generate curated Player Guide & Downloads pages
writePage(
  'guide/getting-started.md',
  `# Getting Started

**Glorious Republic Mod Loader (GRML)** is a native C++20 mod loader, launcher, and pure-C SDK for **Workers & Resources: Soviet Republic** (\`SOVIET64.exe\` \`1.2.0.9+\`).

## Quick Start

1. Download the latest release from [Downloads](/guide/downloads) (or subscribe on Steam Workshop).
2. Extract \`GloriousRepublicModLoader.exe\`, \`grml_runtime.dll\`, and \`grml_offsets.ini\` to any folder.
3. Run \`GloriousRepublicModLoader.exe\`.
4. Enable the mods you want (from Steam Workshop \`784150\`, \`plugins/\`, or \`workshop_wip/\`) and click **Launch WRSR**.
5. Press **\`F9\`** in-game to open the **GRML Mod Settings** overlay.

### Linux / Steam (Proton)

1. Extract \`GloriousRepublicModLoader.exe\`, \`grml_runtime.dll\`, and \`grml_offsets.ini\` into your **Workers & Resources: Soviet Republic** game folder (next to \`SOVIET64.exe\`).
2. In Steam, right-click **Workers & Resources: Soviet Republic** → **Properties** → **General** → **Launch Options** and paste:
   \`\`\`bash
   WINEDLLOVERRIDES="grml_runtime=n,b" gamemoderun bash -c 'c=("$@"); c[-1]="$PWD/GloriousRepublicModLoader.exe"; exec "\${c[@]}"' _ %command%
   \`\`\`
   *(Remove \`gamemoderun\` if GameMode is not installed. If you keep GRML in another folder such as the Workshop directory, replace \`$PWD/GloriousRepublicModLoader.exe\` with the full path to \`GloriousRepublicModLoader.exe\`.)*
3. Click **Play** in Steam — GRML will launch inside the game's Proton prefix (using your default browser if WebView2 is unavailable).
   *(Thanks to [Chimera](https://steamcommunity.com/profiles/76561198081622776) for figuring out the Proton launch command!)*

## Backwards Compatibility

GRML loads all existing WRSR native mod formats out of the box:

- \`*.grml.json\` (GRML native ABI)
- Legacy \`*.rml.json\` manifests & **RML API v1** (\`RmlPluginQuery\` / \`RmlPluginLoad\`)
- **TesmioLoader API v3/v4** (\`TsmPluginApiVersion\` / \`TsmPluginInit\` / \`TsmPluginStart\`)
- Manifestless native DLLs & \`Local\\WRSR_ModOverlay_<PID>\` docking

## Launcher & In-Game UI

<div class="grml-gallery">
  <figure>
    <img src="/screenshots/01_mods.png" alt="GRML Launcher Mods View" />
    <figcaption>Mod Manager with search, ABI badges, and compatibility checks</figcaption>
  </figure>
  <figure>
    <img src="/screenshots/02_playlists.png" alt="GRML Playlists" />
    <figcaption>Reusable mod Playlists</figcaption>
  </figure>
  <figure>
    <img src="/screenshots/03_overrides.png" alt="GRML Asset Overrides" />
    <figcaption>Non-destructive Media VFS Asset Overrides</figcaption>
  </figure>
  <figure>
    <img src="/screenshots/04_save_inspector_overview.png" alt="GRML Save Inspector" />
    <figcaption>Save Inspector with statistics dashboards and missing Workshop IDs</figcaption>
  </figure>
  <figure>
    <img src="/screenshots/07_settings_launcher.png" alt="GRML Settings" />
    <figcaption>Loader Settings — launcher, discovery, and in-game options</figcaption>
  </figure>
  <figure>
    <img src="/screenshots/08_offsets.png" alt="GRML Offsets & Signatures" />
    <figcaption>Multi-version AOB Offsets & OTA Updates</figcaption>
  </figure>
  <figure>
    <img src="/screenshots/09_ingame_overlay.jpg" alt="GRML In-Game F9 Overlay" />
    <figcaption>In-Game F9 Settings Hub with live hook telemetry</figcaption>
  </figure>
</div>
`
)

writePage(
  'guide/downloads.md',
  `<script setup>
import { onMounted, ref } from 'vue'

const meta = ref(null)

onMounted(async () => {
  try {
    const res = await fetch('/GloriousRepublicModLoader/dev-build.json', { cache: 'no-store' })
    if (res.ok) meta.value = await res.json()
  } catch {
    // Optional metadata file on GitHub Pages
  }
})
</script>

# Downloads & Dev Builds

## Stable Releases

Download tagged releases from [GitHub Releases](https://github.com/ZydraHydra/GloriousRepublicModLoader/releases) or subscribe on [Steam Workshop (ID 3846999477)](https://steamcommunity.com/sharedfiles/filedetails/?id=3846999477).

## Automated Dev Build (\`main\`)

Every push to \`main\` publishes the latest Windows x64 dev build directly to this GitHub Pages site:

- **Download:** <a href="/GloriousRepublicModLoader/GRML-dev-latest-win64.zip" download><code>GRML-dev-latest-win64.zip</code></a>
- **Checksum:** <a href="/GloriousRepublicModLoader/GRML-dev-latest-win64.zip.sha256" download><code>GRML-dev-latest-win64.zip.sha256</code></a>
- **Changelog:** <a href="/GloriousRepublicModLoader/changelog.txt" target="_blank"><code>changelog.txt</code></a>

<div v-if="meta" style="margin-top: 1rem; padding: 0.9rem 1.1rem; border: 1px solid var(--vp-c-divider); border-radius: 8px; background: var(--vp-c-bg-soft);">
  <div style="font-weight: 600; margin-bottom: 0.4rem;">Latest Deployed Dev Build</div>
  <ul style="margin: 0;">
    <li><strong>Base Version:</strong> <code>{{ meta.version }}</code></li>
    <li><strong>Commit:</strong> <code>{{ meta.shortSha }}</code> ({{ meta.message }})</li>
    <li><strong>Built:</strong> {{ meta.builtUtc }}</li>
    <li><strong>SHA-256:</strong> <code style="word-break: break-all;">{{ meta.sha256 }}</code></li>
  </ul>
</div>

> [!WARNING]
> Dev builds track \`main\` directly and may contain experimental changes. Back up your saves in \`media_soviet\\save\\\` before testing.
`
)

console.log('[sync-docs] Synced documentation and assets into website/.')
