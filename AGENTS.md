# Engine builds

- Follow the [build guide](.github/workflows/build.md). Build only on the GitHub Actions Windows runner using the manual `Build` workflow.
- Fix errors on the same runner and copy the fixes back locally before exiting SSH.
- When asked to deploy, use that run’s `AnomalyDX11AVX.exe` and matching PDB. Do not rebuild after syncing or pushing the fixes.
