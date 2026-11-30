import { defineConfig } from 'vitepress'

const repo = 'https://github.com/bacteriafield/btd'

// https://vitepress.dev/reference/site-config
export default defineConfig({
  title: 'Better Than DNF',
  description: 'Better Than DNF: an RPM helper that answers dnf5 queries 9x faster',
  // No `base` here: .github/workflows/pages.yml passes the one GitHub
  // Pages serves the site under with --base, so local dev stays at '/'.

  // https://vitepress.dev/reference/default-theme-config
  themeConfig: {
    nav: [
      { text: 'Guide', link: '/guide' },
      { text: 'Autoremove', link: '/autoremove' },
      { text: 'How it works', link: '/how-it-works' },
      { text: 'Releases', link: `${repo}/releases` }
    ],

    // One sidebar for every page: the site is only three of them.
    sidebar: [
      {
        text: 'Guide',
        items: [
          { text: 'Install', link: '/guide#install' },
          { text: 'Usage', link: '/guide#usage' },
          { text: 'Benchmarks', link: '/guide#benchmarks' }
        ]
      },
      {
        text: 'Autoremove',
        items: [
          { text: 'Overview', link: '/autoremove' },
          { text: 'What "no longer needed" means', link: '/autoremove#what-no-longer-needed-means' },
          { text: 'How btd decides', link: '/autoremove#how-btd-decides' },
          { text: 'How it is tested', link: '/autoremove#how-it-is-tested' }
        ]
      },
      {
        text: 'Internals',
        items: [
          { text: 'How it works', link: '/how-it-works' },
          { text: "Reading dnf5's cache", link: '/how-it-works#reading-dnf5-s-cache' },
          { text: 'Architecture', link: '/how-it-works#architecture' }
        ]
      }
    ],

    // Built-in client-side search, no external service.
    search: { provider: 'local' },

    socialLinks: [{ icon: 'github', link: repo }],

    editLink: {
      pattern: `${repo}/edit/main/docs/:path`,
      text: 'Edit this page on GitHub'
    },

    footer: {
      message: 'Released under the MIT License.',
      copyright: 'Copyright © 2026 Evandro'
    }
  }
})
