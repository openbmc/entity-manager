cpp_args_em = cpp_args + ['-DBOOST_ASIO_DISABLE_THREADS']

if get_option('runtime-validate-json')
    cpp_args_em += ['-DENABLE_RUNTIME_VALIDATE_JSON=true']
else
    cpp_args_em += ['-DENABLE_RUNTIME_VALIDATE_JSON=false']
endif

allowed = get_option('new-device-detection')
cpp_args_em += '-DEM_CACHE_CONFIGURATION=' + allowed.to_string()

em_deps = [
    boost,
    nlohmann_json_dep,
    phosphor_dbus_interfaces_dep,
    phosphor_logging_dep,
    sdbusplus,
    valijson,
]

entity_manager_lib = static_library(
    'entity-manager',
    'entity_manager.cpp',
    'config_cache.cpp',
    'configuration.cpp',
    'config_pointer.cpp',
    'em_config.cpp',
    'system_configuration.cpp',
    'expression.cpp',
    'dbus_interface.cpp',
    'perform_scan.cpp',
    'perform_probe.cpp',
    'schema_dbus_types.cpp',
    'object_mapper.cpp',
    'probe_lexer.cpp',
    'probe_parser.cpp',
    'sha256.cpp',
    'power_status_monitor.cpp',
    'overlay.cpp',
    'topology.cpp',
    'utils.cpp',
    'log_device_inventory.cpp',
    cpp_args: cpp_args_em,
    dependencies: em_deps,
    link_with: utils_lib,
)

if get_option('validate-json') or get_option('tests').allowed()

    native_json_dep = dependency(
        'nlohmann_json',
        native: true,
        include_type: 'system',
    )
    native_threads_dep = dependency('threads', native: true)
    config_validation_native_lib = static_library(
        'config-validation-native',
        'config_validation.cpp',
        native: true,
        override_options: ['cpp_std=c++23'],
        dependencies: [native_json_dep, valijson],
    )

    config_validator = executable(
        'validate-configs',
        'validate_configs.cpp',
        native: true,
        override_options: ['cpp_std=c++23'],
        cpp_args: ['-DEM_SOURCE_ROOT="' + meson.project_source_root() + '"'],
        dependencies: [
            native_json_dep,
            valijson,
            native_threads_dep,
        ],
        link_with: config_validation_native_lib,
    )

    if get_option('validate-json')

        validate_configs_cpp = custom_target(
            'validate_configs_cpp',
            command: [config_validator, '--continue'],
            depend_files: config_files,
            build_by_default: true,
            capture: true,
            output: 'validate_configs_cpp.log',
        )
    endif

endif

executable(
    'entity-manager',
    'main.cpp',
    cpp_args: cpp_args_em,
    dependencies: em_deps,
    link_with: entity_manager_lib,
    install: true,
    install_dir: installdir,
)

