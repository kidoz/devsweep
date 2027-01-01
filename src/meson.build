core = static_library('space_core', 'core/core.cpp')
core_dep = declare_dependency(
  link_with : core,
  include_directories : include_directories('core'),
)

providers = static_library('space_providers',
  'providers/actions.cpp',
  'providers/filesystem.cpp',
  'providers/registry.cpp',
  'providers/caches.cpp',
  'providers/cargo.cpp',
  'providers/docker.cpp',
  'providers/inventory.cpp',
  'providers/rules.cpp',
  'providers/process.cpp',
  'providers/temporary.cpp',
  'providers/tool_json.cpp',
  dependencies : [core_dep, json, threads, lua],
  cpp_args : lua.found() ? ['-DHAVE_LUA'] : [],
)
providers_dep = declare_dependency(
  link_with : providers,
  include_directories : include_directories('providers'),
  dependencies : core_dep,
)

change_deps = []
if host_machine.system() == 'darwin'
  change_deps += dependency('appleframeworks', modules : ['CoreServices', 'CoreFoundation'])
endif

app = static_library('space_app',
  'app/application.cpp',
  'app/changes.cpp',
  'app/discovery.cpp',
  'app/monitoring.cpp',
  'app/options.cpp',
  'app/packages.cpp',
  'app/resources.cpp',
  'app/rule_service.cpp',
  'app/rule_sources.cpp',
  'app/report.cpp',
  'app/session.cpp',
  'app/store.cpp',
  dependencies : [providers_dep, threads, sqlite, json] + change_deps,
  cpp_args : sqlite.found() ? ['-DHAVE_SQLITE'] : [],
)
space_app_dep = declare_dependency(
  link_with : app,
  include_directories : include_directories('app'),
  dependencies : [core_dep, threads],
)

if nk.found()
  controller = static_library('desktop_controller', 'desktop/session_controller.cpp', 'desktop/plugin_manager.cpp',
    dependencies : [space_app_dep, nk],
  )
  controller_dep = declare_dependency(
    link_with : controller,
    include_directories : include_directories('desktop'),
    dependencies : [space_app_dep, nk],
  )
endif
