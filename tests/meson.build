test('providers', executable('providers-test', 'providers.cpp', dependencies : [space_app_dep, providers_dep]))
test('core', executable('core-test', 'core.cpp', dependencies : core_dep))
test('session', executable('session-test', 'session.cpp', dependencies : space_app_dep))

python = import('python').find_installation(required : false)
if python.found()
  test('release tooling', python, args : files('release.py'))
  test('release preparation', python, args : files('preparation.py'))
  test('inventory', python, args : [files('inventory.py'), cli])
  rule_args = lua.found() ? [] : ['--disabled']
  test('inventory rules', python, args : [files('rules.py'), cli] + rule_args, timeout : 180)
  if sqlite.found()
    test('workflows', python, args : [files('workflows.py'), cli], timeout : 240)
  endif
endif

if nk.found()
  test('sdk consumer', executable('sdk-smoke', 'sdk.cpp', dependencies : nk))
  if sqlite.found()
    dashboard_test = executable('dashboard-test', 'desktop.cpp', dependencies : controller_dep,
                                cpp_args : lua.found() ? ['-DTEST_LUA'] : [])
    test('dashboard', dashboard_test, timeout : 180, is_parallel : false)
  endif
endif

if sqlite.found()
  test('dependencies', executable('dependencies-test', 'dependencies.cpp', dependencies : space_app_dep),
       timeout : 180, is_parallel : false)
  test('plans', executable('plans-test', 'plans.cpp', dependencies : space_app_dep), timeout : 180, is_parallel : false)
endif
test('native changes', executable('changes-test', 'changes.cpp', dependencies : space_app_dep))

cache_flags = []
cache_deps = [space_app_dep]
if sqlite.found()
  cache_flags += ['-DTEST_SQLITE']
  cache_deps += [sqlite]
endif
if lua.found()
  cache_flags += ['-DTEST_LUA']
endif
test('scan cache', executable('scan-cache-test', 'scan_cache.cpp', dependencies : cache_deps,
                              cpp_args : cache_flags))
benchmark('scan performance', executable('scan-benchmark', 'scan_benchmark.cpp',
          dependencies : [space_app_dep, providers_dep], cpp_args : cache_flags, build_by_default : false),
          timeout : 180)
