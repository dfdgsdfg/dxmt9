# tests/native/bridge

Wine PE/unix canonical wire-format, chunk registry/validation, Low4GB backing,
provider ingress/routing, and PE↔unix trace/query schema specs.

## Running

```sh
meson test -C build --suite bridge
```

## Conventions

- Pure C++ CPU tests only (no `.mm` or Apple/Metal framework imports).
- Register targets in `tests/native/bridge/meson.build` with `suite: ['bridge', 'cpu']`.
