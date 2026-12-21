import { defineConfig } from 'vitepress'

const repo = 'https://github.com/bacteriafield/btd'

// https://vitepress.dev/reference/site-config
export default defineConfig({
  title: 'Better Than DNF',
  description: 'Better Than DNF: an RPM package manager for Fedora with the answers of dnf5, much faster',
  // No `base` here: .github/workflows/pages.yml passes the one GitHub
  // Pages serves the site under with --base, so local dev stays at '/'.

  // https://vitepress.dev/reference/default-theme-config
  themeConfig: {
    nav: [
      { text: 'Guide', link: '/guide' },
      { text: 'Transactions', link: '/transactions' },
      { text: 'Autoremove', link: '/autoremove' },
      { text: 'How it works', link: '/how-it-works' },
      { text: 'Releases', link: `${repo}/releases` }
    ],

    // One sidebar for every page: the site is only a few of them.
    sidebar: [
      {
        text: 'Guide',
        items: [
          { text: 'Install', link: '/guide#install' },
          { text: 'Usage', link: '/guide#usage' },
          { text: 'Queries', link: '/guide#queries' },
          { text: 'Benchmarks', link: '/guide#benchmarks' }
        ]
      },
      {
        text: 'Transactions',
        items: [
          { text: 'Overview', link: '/transactions' },
          { text: 'Where a package comes from', link: '/transactions#where-a-package-comes-from' },
          { text: 'Options', link: '/transactions#options' },
          { text: 'Taking it back', link: '/transactions#taking-it-back' },
          { text: 'Safety', link: '/transactions#safety' }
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
          { text: 'Architecture', link: '/how-it-works#architecture' },
          { text: 'How it is tested', link: '/how-it-works#how-it-is-tested' }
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
