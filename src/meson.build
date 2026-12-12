cpp_args = boost_args + ['-DPACKAGE_DIR="' + packagedir + '/"']
cpp_args += ['-DSYSCONF_DIR="' + sysconfdir + '/"']
fru_resize_arg = '-DENABLE_FRU_AREA_RESIZE=' + (
    get_option('fru-device-resizefru') ? '1' : '0'
)
installdir = join_paths(get_option('libexecdir'), 'entity-manager')

utils_lib = static_library(
    'utils',
    'utils.cpp',
    'dbus_util.cpp',
    dependencies: [boost, phosphor_logging_dep, sdbusplus],
)

subdir('entity_manager')

if get_option('fru-device')
    subdir('fru_device')
endif

if get_option('devicetree-vpd')
    subdir('devicetree_vpd_parser')
endif

if get_option('gpio-presence')
    subdir('gpio-presence')
endif
