test_boost_args = boost_args + ['-DBOOST_ASIO_DISABLE_THREADS'] + [
    '-DENABLE_FRU_UPDATE_PROPERTY=1',
]
gtest = dependency('gtest', main: true, disabler: true, required: false)
gmock = dependency('gmock', disabler: true, required: false)

if not (gtest.found() and gmock.found())
    cmake = import('cmake')
    gtest_subproject = cmake.subproject('gtest')
    cm_gtest = gtest_subproject.dependency('gtest')
    cm_gtest_main = gtest_subproject.dependency('gtest_main')
    gtest = declare_dependency(dependencies: [cm_gtest, cm_gtest_main, threads])
    gmock = gtest_subproject.dependency('gmock')

endif

test_include_dir = include_directories('../src')

subdir('entity_manager')

test(
    'test_fru_utils',
    executable(
        'test_fru_utils',
        'fru_device/test_fru-utils.cpp',
        'fru_device/test_gzip-utils.cpp',
        '../src/fru_device/fru_utils.cpp',
        '../src/fru_device/fru_reader.cpp',
        '../src/fru_device/gzip_utils.cpp',
        cpp_args: test_boost_args,
        dependencies: [
            boost,
            gmock,
            gtest,
            libxml2_dep,
            phosphor_logging_dep,
            sdbusplus,
            zlib_dep,
        ],
        link_with: utils_lib,
        include_directories: test_include_dir,
    ),
)

test(
    'test_topology',
    executable(
        'test_topology',
        'entity_manager/test_topology.cpp',
        '../src/entity_manager/topology.cpp',
        cpp_args: test_boost_args,
        dependencies: [gtest, gmock, nlohmann_json_dep, phosphor_logging_dep],
        include_directories: test_include_dir,
    ),
)

# GNU ld wraps libgpiod calls for hardware-independent failure tests.
# The hard-coded names depend on libgpiod v1 and the libstdc++ cxx11 ABI.
# Keep them in sync with the asm labels in test_gpio_presence.cpp.
gpio_find_line_prefix = '_ZN5gpiod9find_lineERKNSt7__cxx1112basic_string'
gpio_find_line_suffix = 'IcSt11char_traitsIcESaIcEEE'

test(
    'test_gpio_presence',
    executable(
        'test_gpio_presence',
        'gpio-presence/test_gpio_presence.cpp',
        cpp_args: test_boost_args,
        link_args: [
            '-Wl,--wrap=' + gpio_find_line_prefix + gpio_find_line_suffix,
            '-Wl,--wrap=_ZNK5gpiod4linentEv',
            '-Wl,--wrap=_ZNK5gpiod4line7requestERKNS_12line_requestEi',
            '-Wl,--wrap=_ZNK5gpiod4line12event_get_fdEv',
            '-Wl,--wrap=_ZNK5gpiod4line7releaseEv',
            '-Wl,--wrap=_ZNK5gpiod4line9get_valueEv',
        ],
        include_directories: test_include_dir,
        dependencies: [boost, gtest, gmock, phosphor_logging_dep, libgpio_dep],
        link_with: gpio_presence_lib,
    ),
)

test(
    'test_utils',
    executable(
        'test_utils',
        'test_utils.cpp',
        include_directories: test_include_dir,
        link_with: utils_lib,
        dependencies: [gtest, phosphor_logging_dep, sdbusplus],
    ),
)

test(
    'test_dbus_util',
    executable(
        'test_dbus_util',
        'test_dbus_util.cpp',
        '../src/dbus_util.cpp',
        include_directories: test_include_dir,
        dependencies: [gtest],
    ),
)

test(
    'test_gpio_presence_state',
    executable(
        'test_gpio_presence_state',
        'gpio-presence/test_gpio_presence_state.cpp',
        cpp_args: test_boost_args,
        include_directories: test_include_dir,
        dependencies: [boost, gtest, gmock, phosphor_logging_dep, libgpio_dep],
        link_with: gpio_presence_lib,
    ),
)
