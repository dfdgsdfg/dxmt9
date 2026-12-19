# Unified formal-bound verification test entrypoint (`tests/verification/`).

subdir('property')

if get_option('dxmt9_ephyra')
  subdir('fuzz')
endif

test('dxmt9-genmc-smoke', bash,
     args: [join_paths(meson.current_source_dir(), 'genmc/run_genmc.sh')],
     suite: ['verification', 'cpu'])
