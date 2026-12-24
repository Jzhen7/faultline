import react from "@vitejs/plugin-react";
import { defineConfig } from "vite";

// Relative URLs, so the site works at any path on a static host.
export default defineConfig({ base: "./", plugins: [react()], worker: { format: "es" } });
