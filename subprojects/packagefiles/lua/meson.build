project('lua', 'c', version : '5.5.1', default_options : ['c_std=c99', 'warning_level=1'])

# Only the VM, compiler and C API helpers. No interpreter or standard libraries.
vm = static_library('lua',
  'src/lapi.c', 'src/lauxlib.c', 'src/lcode.c', 'src/lctype.c',
  'src/ldebug.c', 'src/ldo.c', 'src/ldump.c', 'src/lfunc.c',
  'src/lgc.c', 'src/llex.c', 'src/lmem.c', 'src/lobject.c',
  'src/lopcodes.c', 'src/lparser.c', 'src/lstate.c', 'src/lstring.c',
  'src/ltable.c', 'src/ltm.c', 'src/lundump.c', 'src/lvm.c', 'src/lzio.c',
  dependencies : meson.get_compiler('c').find_library('m'),
)
lua_dep = declare_dependency(link_with : vm, include_directories : include_directories('src'))
