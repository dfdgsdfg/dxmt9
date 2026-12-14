# tests/native/pe

Pure PE-side unit and contract specs (`src/d3d9/pe/`): StateBlock shadow
algebra, retainers, settlement/commit transitions, COM membership/cache,
surface/buffer/constant sub-components. All run CPU-only with zero Wine,
Unix provider, or Metal runtime dependencies.

## Conventions

- No Objective-C++ (`.mm`), Apple/Metal headers, or `src/dxmt9/` / `src/d3d9/{core,provider}/` includes.
- Register targets in `tests/native/pe/meson.build` with `suite: ['pe', 'cpu']`.
