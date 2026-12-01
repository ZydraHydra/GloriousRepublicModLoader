import adapter from '@sveltejs/adapter-static';
import { sveltekit } from '@sveltejs/kit/vite';
import { vitePreprocess } from '@sveltejs/vite-plugin-svelte';
import { defineConfig } from 'vite';

export default defineConfig({
	plugins: [
		sveltekit({
			preprocess: vitePreprocess(),
			// SvelteKit 3 removed the built-in `$lib` alias and `files.lib`.
			// Keep `$lib` pointing at the launcher UI lib directory.
			alias: {
				$lib: 'src/launcher/ui/lib'
			},
			outDir: 'build/.svelte-kit',
			files: {
				assets: 'src/launcher/ui/static',
				routes: 'src/launcher/ui/routes',
				appTemplate: 'src/launcher/ui/app.html'
			},
			adapter: adapter({
				pages: 'build/dist',
				assets: 'build/dist',
				fallback: 'index.html',
				precompress: false,
				strict: true
			})
		})
	],
	server: {
		proxy: {
			'/api': 'http://127.0.0.1:8000'
		}
	}
});
