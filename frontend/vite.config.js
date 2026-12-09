import { defineConfig } from "vite";
import react from "@vitejs/plugin-react";
import path from "node:path";

// The C++ server preloads exactly four files from web/: index.html, app.css,
// app.js, favicon.svg — so the build emits those exact names into ../web.
export default defineConfig({
  plugins: [react()],
  build: {
    outDir: path.resolve(__dirname, "../web"),
    emptyOutDir: true,
    rollupOptions: {
      output: {
        entryFileNames: "app.js",
        chunkFileNames: "app.js",
        assetFileNames: (info) =>
          info.name && info.name.endsWith(".css") ? "app.css" : "[name][extname]",
      },
    },
  },
});
