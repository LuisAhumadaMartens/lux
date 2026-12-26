import { unified } from '@astrojs/markdown-remark';
import sitemap from '@astrojs/sitemap';
import starlight from '@astrojs/starlight';
import { defineConfig, passthroughImageService } from 'astro/config';
import rehypeMermaid from 'rehype-mermaid';
import { mkdir, readFile, writeFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import { applyPolicy, documentationPolicy } from './scripts/content-security-policy.mjs';
import { generateWebIcons } from './scripts/generate-brand-icons.mjs';
import { sidebar } from './src/docs.mjs';
import { generateSocialImages } from './scripts/generate-social-images.mjs';
import { encodeWoff2 } from './scripts/woff2.mjs';
import { socialImageTags } from './src/website/metadata.mjs';
import { remarkRepositoryLinks } from './src/remark-repository-links.mjs';
import { hiddenPages, repository, repositoryBranch, siteLanguage, sitePath, siteUrl } from './src/site.mjs';

async function generateWebFont(output) {
  const font = await readFile(new URL('./public/fonts/open-sans/OpenSans.ttf', import.meta.url));
  const directory = new URL('./fonts/open-sans/', output);
  await mkdir(directory, { recursive: true });
  await writeFile(new URL('./OpenSans.woff2', directory), encodeWoff2(font));
}

export default defineConfig({
  site: siteUrl.href,
  base: sitePath,
  trailingSlash: 'always',
  image: { service: passthroughImageService() },
  markdown: {
    processor: unified({
      remarkPlugins: [[remarkRepositoryLinks, { base: sitePath, repository, branch: repositoryBranch }]],
      rehypePlugins: [[rehypeMermaid, { strategy: 'inline-svg', colorScheme: 'light' }]],
    }),
  },
  integrations: [
    sitemap({ filter: (page) => !hiddenPages.some((path) => new URL(page).pathname.endsWith(path)) }),
    starlight({
      title: 'Lux',
      description: 'A portable media player engine with an HTMLMediaElement-shaped API on every platform.',
      favicon: '/favicon.svg',
      logo: {
        light: '../../brand/lux-mark-light-fill.svg',
        dark: '../../brand/lux-mark.svg',
        alt: '',
      },
      plugins: [{
        name: 'lux-brand-icons',
        hooks: {
          'config:setup': ({ command, updateConfig, addIntegration }) => {
            if (command !== 'build') return;
            updateConfig({
              head: [
                { tag: 'link', attrs: { rel: 'apple-touch-icon', href: sitePath + 'apple-touch-icon.png' } },
                { tag: 'link', attrs: { rel: 'manifest', href: sitePath + 'manifest.webmanifest' } },
                ...socialImageTags('en').map((attrs) => ({ tag: 'meta', attrs })),
              ],
            });
            addIntegration({
              name: 'lux-brand-icons',
              hooks: {
                'astro:build:done': async ({ dir }) => {
                  await generateWebIcons(fileURLToPath(dir));
                  await generateSocialImages(fileURLToPath(dir));
                  await generateWebFont(dir);
                  await applyPolicy(fileURLToPath(dir), documentationPolicy);
                },
              },
            });
          },
        },
      }],
      components: { Search: './src/components/Search.astro' },
      locales: { root: { label: 'English', lang: siteLanguage } },
      social: [{ icon: 'github', label: 'GitHub', href: repository }],
      sidebar: sidebar(),
      customCss: ['./src/styles/site.css'],
      disable404Route: true,
    }),
  ],
});
