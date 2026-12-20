# scripts/build_apps

D3D9 sample-app build helpers. Each script invokes the appropriate Meson
configure + ninja target (or downloads SDK assets) for one experiment app.
None of these are wired to Meson tests; they are launched manually or by
`scripts/run_apps/`.

- `build_conf-d3d9-triangle.sh` — builds `conf-d3d9-triangle-{x64,x86}.exe`
  smoke fixture.
- `build_tool-winctl.sh` — builds `tool-winctl-{x64,x86}.exe` Win32 GUI
  automation helper used by wild benchmark launchers.
