import { defineConfig } from 'vitepress'

export default defineConfig({
  title: 'GRML',
  titleTemplate: ':title — Glorious Republic Mod Loader',
  description: 'Native Mod Loader, F9 In-Game Settings Hub & Pure-C Plugin SDK for Workers & Resources: Soviet Republic',
  base: '/GloriousRepublicModLoader/',
  appearance: 'dark',
  cleanUrls: true,
  ignoreDeadLinks: true,

  head: [
    ['link', { rel: 'icon', type: 'image/png', href: '/GloriousRepublicModLoader/logo.png' }],
    ['meta', { property: 'og:type', content: 'website' }],
    ['meta', { property: 'og:title', content: 'Glorious Republic Mod Loader (GRML)' }],
    ['meta', { property: 'og:description', content: 'Native Mod Loader, F9 In-Game Settings Hub & Pure-C Plugin SDK for Workers & Resources: Soviet Republic' }],
    ['meta', { property: 'og:image', content: 'https://zydrahydra.github.io/GloriousRepublicModLoader/social-preview.png' }],
  ],

  themeConfig: {
    logo: '/logo.png',
    siteTitle: 'GRML Docs',

    nav: [
      { text: 'Guide', link: '/guide/getting-started' },
      { text: 'Compatible Mods', link: '/guide/compatible-mods' },
      { text: 'Modder SDK', link: '/modders/plugin-sdk' },
      { text: 'Reference', link: '/reference/architecture' },
      { text: 'Downloads', link: '/guide/downloads' },
    ],

    sidebar: {
      '/guide/': [
        {
          text: 'Players & Users',
          items: [
            { text: 'Getting Started', link: '/guide/getting-started' },
            { text: 'Compatible Mods', link: '/guide/compatible-mods' },
            { text: 'Downloads & Dev Builds', link: '/guide/downloads' },
            { text: 'Translating GRML', link: '/guide/translating' },
          ],
        },
      ],
      '/modders/': [
        {
          text: 'Mod Author SDK',
          items: [
            { text: 'Plugin SDK (Pure-C ABI)', link: '/modders/plugin-sdk' },
            { text: 'Declarative UI (.ui.yaml)', link: '/modders/declarative-ui' },
            { text: 'Asset Override Layouts', link: '/modders/asset-overrides' },
            { text: 'Hooking & Performance Rules', link: '/modders/hooking-rules' },
            { text: 'Offsets & Signatures', link: '/modders/offsets' },
          ],
        },
      ],
      '/reference/': [
        {
          text: 'Technical Reference',
          items: [
            { text: 'Architecture', link: '/reference/architecture' },
            { text: 'Offset Catalog', link: '/reference/offset-catalog' },
            { text: 'MCP Server', link: '/reference/mcp-server' },
            { text: 'Save Inspector', link: '/reference/save-inspector' },
          ],
        },
      ],
    },

    search: {
      provider: 'local',
    },

    socialLinks: [
      { icon: 'github', link: 'https://github.com/ZydraHydra/GloriousRepublicModLoader' },
    ],

    footer: {
      message: 'Glorious Republic Mod Loader — Built for Workers & Resources: Soviet Republic (1.2.0.9+)',
      copyright: 'MIT License · ZydraHydra',
    },
  },
})
