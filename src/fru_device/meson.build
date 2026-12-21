cpp_args_fd = cpp_args
if get_option('fru-device-resizefru')
    cpp_args_fd = cpp_args_fd + ['-DENABLE_FRU_AREA_RESIZE']
endif
detect_mode = get_option('fru-device-16bitdetectmode')

cpp_args_fd += [
    '-DFRU_DEVICE_16BITDETECTMODE="' + detect_mode + '"',
    '-DENABLE_FRU_UPDATE_PROPERTY=' + (
        get_option('fru-device-update-property') == 'all' ? '1' : '0'
    ),
]

fru_device_deps = [
    boost,
    i2c,
    libxml2_dep,
    nlohmann_json_dep,
    phosphor_logging_dep,
    sdbusplus,
    threads,
    valijson,
    zlib_dep,
]

fru_device_lib = static_library(
    'fru-device',
    'block_list.cpp',
    'fru_device.cpp',
    'fru_reader.cpp',
    'fru_utils.cpp',
    'gzip_utils.cpp',
    'neard_dbus.cpp',
    'nfc.cpp',
    cpp_args: cpp_args_fd,
    dependencies: fru_device_deps,
    link_with: utils_lib,
)

executable(
    'fru-device',
    'i2c.cpp',
    'main.cpp',
    'sysfs.cpp',
    cpp_args: cpp_args_fd,
    dependencies: fru_device_deps,
    link_with: fru_device_lib,
    install: true,
    install_dir: installdir,
)

