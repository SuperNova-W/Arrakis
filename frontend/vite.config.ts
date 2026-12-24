import { defineConfig, loadEnv } from 'vite'
import react from '@vitejs/plugin-react'

export default defineConfig(({ mode }) => {
  const env = loadEnv(mode, '.', '')
  const marketApiTarget = env.VITE_MARKET_API_PROXY_TARGET || 'http://localhost:8080'

  return {
    plugins: [react()],
    server: {
      proxy: {
        '/api': {
          target: marketApiTarget,
          changeOrigin: true,
        },
        '/ws': {
          target: marketApiTarget,
          changeOrigin: true,
          ws: true,
        },
      },
    },
  }
})
