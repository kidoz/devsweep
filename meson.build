project('devsweep', 'cpp', version : '0.12.0', meson_version : '>=1.1',
        default_options : ['cpp_std=c++20', 'warning_level=3',
                           'force_fallback_for=json-c,sqlite3,nodalkit,lua'])

if host_machine.system() not in ['darwin', 'linux']
  error('DevSweep supports macOS and Linux.')
endif

threads = dependency('threads')
json = dependency('json-c', include_type : 'system',
                  fallback : ['json-c', 'json_c_dep'],
                  default_options : ['warning_level=1', 'default_library=static'])
sqlite = dependency('sqlite3', version : '>=3.31', required : get_option('history'),
                    fallback : 'sqlite3',
                    default_options : ['warning_level=1', 'default_library=static', 'all-extensions=disabled'])
nk = dependency('nodalkit', version : '==0.10.0', required : get_option('desktop'),
                fallback : ['nodalkit', 'nk_dep'])

lua = dependency('lua', version : '==5.5.1', required : get_option('lua'),
                 include_type : 'system', fallback : ['lua', 'lua_dep'])

subdir('src')

cli = executable('devsweep', 'src/cli/main.cpp', dependencies : space_app_dep, install : true)
if nk.found()
  executable('devsweep-desktop', 'src/desktop/main.cpp', dependencies : controller_dep, install : true)
  if host_machine.system() == 'linux'
    install_data('packaging/devsweep.desktop', install_dir : get_option('datadir') / 'applications')
    install_data('packaging/devsweep.svg', install_dir : get_option('datadir') / 'icons/hicolor/scalable/apps')
  endif
endif

subdir('tests')
