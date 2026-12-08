test(
    'test_entity_manager',
    executable(
        'test_entity_manager',
        'test_entity-manager.cpp',
        cpp_args: test_boost_args,
        dependencies: [
            boost,
            gtest,
            nlohmann_json_dep,
            phosphor_logging_dep,
            sdbusplus,
            valijson,
        ],
        link_with: [entity_manager_lib, utils_lib],
        include_directories: test_include_dir,
    ),
)

test(
    'test_perform_probe',
    executable(
        'test_perform_probe',
        'test_perform_probe.cpp',
        cpp_args: test_boost_args,
        dependencies: [
            boost,
            gtest,
            nlohmann_json_dep,
            phosphor_logging_dep,
            sdbusplus,
        ],
        link_with: entity_manager_lib,
        include_directories: test_include_dir,
    ),
)

test_perform_scan = executable(
    'test_perform_scan',
    'test_perform_scan.cpp',
    cpp_args: test_boost_args,
    dependencies: [
        boost,
        gtest,
        nlohmann_json_dep,
        phosphor_logging_dep,
        sdbusplus,
        valijson,
    ],
    link_with: [entity_manager_lib, utils_lib],
    include_directories: test_include_dir,
)

test(
    'test_expression',
    executable(
        'test_expression',
        'test_expression.cpp',
        cpp_args: test_boost_args,
        dependencies: [
            boost,
            gtest,
            nlohmann_json_dep,
            phosphor_logging_dep,
            sdbusplus,
            valijson,
        ],
        link_with: [entity_manager_lib, utils_lib],
        include_directories: test_include_dir,
    ),
)

test(
    'test_perform_scan',
    find_program('dbus-run-session'),
    args: ['--', test_perform_scan],
)

test(
    'test_probe_lexer',
    executable(
        'test_probe_lexer',
        'test_probe_lexer.cpp',
        '../../src/entity_manager/probe_lexer.cpp',
        dependencies: [gtest, nlohmann_json_dep],
        include_directories: test_include_dir,
    ),
)

test(
    'test_probe_parser',
    executable(
        'test_probe_parser',
        'test_probe_parser.cpp',
        '../../src/entity_manager/probe_lexer.cpp',
        '../../src/entity_manager/probe_parser.cpp',
        dependencies: [gtest, nlohmann_json_dep, phosphor_logging_dep],
        include_directories: test_include_dir,
    ),
)

test(
    'test_log_device_inventory',
    executable(
        'test_log_device_inventory',
        'log_device_inventory.cpp',
        cpp_args: test_boost_args,
        dependencies: [
            boost,
            gtest,
            nlohmann_json_dep,
            phosphor_logging_dep,
            sdbusplus,
            valijson,
        ],
        link_with: entity_manager_lib,
        include_directories: test_include_dir,
    ),
)

test(
    'test_add_object',
    executable(
        'test_add_object',
        'test_add_object.cpp',
        cpp_args: test_boost_args + [
            '-DSCHEMA_DIR="' + meson.project_source_root() / 'schemas' + '"',
            '-DENABLE_RUNTIME_VALIDATE_JSON=' + get_option(
                'runtime-validate-json',
            ).to_string(),
        ],
        dependencies: [
            boost,
            gtest,
            nlohmann_json_dep,
            phosphor_logging_dep,
            sdbusplus,
            valijson,
        ],
        link_with: [entity_manager_lib, utils_lib],
        include_directories: test_include_dir,
    ),
)

test(
    'test_config_validation',
    executable(
        'test_config_validation',
        'test_config_validation.cpp',
        cpp_args: test_boost_args,
        dependencies: [gtest, nlohmann_json_dep],
        link_with: entity_manager_lib,
        include_directories: test_include_dir,
    ),
)

test(
    'test_em_config',
    executable(
        'test_em_config',
        'test_em_config.cpp',
        cpp_args: test_boost_args,
        dependencies: [
            boost,
            gtest,
            nlohmann_json_dep,
            phosphor_logging_dep,
            sdbusplus,
        ],
        link_with: entity_manager_lib,
        include_directories: test_include_dir,
    ),
)

test(
    'test_overrides',
    executable(
        'test_overrides',
        'test_overrides.cpp',
        cpp_args: test_boost_args + [
            '-DSCHEMA_DIR="' + meson.project_source_root() / 'schemas' + '"',
            '-DEM_CACHE_CONFIGURATION=' + get_option(
                'new-device-detection',
            ).to_string(),
            '-DENABLE_RUNTIME_VALIDATE_JSON=' + get_option(
                'runtime-validate-json',
            ).to_string(),
        ],
        dependencies: [
            boost,
            gtest,
            nlohmann_json_dep,
            phosphor_dbus_interfaces_dep,
            phosphor_logging_dep,
            sdbusplus,
            threads,
        ],
        link_with: entity_manager_lib,
        include_directories: test_include_dir,
    ),
)

test(
    'test_config_pointer',
    executable(
        'test_config_pointer',
        'test_config_pointer.cpp',
        cpp_args: test_boost_args,
        dependencies: [
            boost,
            gtest,
            nlohmann_json_dep,
            phosphor_logging_dep,
            sdbusplus,
        ],
        link_with: entity_manager_lib,
        include_directories: test_include_dir,
    ),
)

test(
    'test_schema_dbus_types',
    executable(
        'test_schema_dbus_types',
        'test_schema_dbus_types.cpp',
        cpp_args: test_boost_args,
        dependencies: [
            boost,
            gtest,
            nlohmann_json_dep,
            phosphor_logging_dep,
            sdbusplus,
            valijson,
        ],
        link_with: [entity_manager_lib, utils_lib],
        include_directories: test_include_dir,
    ),
)

test(
    'test_configuration',
    executable(
        'test_configuration',
        'test_configuration.cpp',
        cpp_args: test_boost_args + [
            '-DSCHEMA_DIR="' + meson.project_source_root() / 'schemas' + '"',
        ],
        dependencies: [
            boost,
            gtest,
            nlohmann_json_dep,
            phosphor_logging_dep,
            sdbusplus,
        ],
        link_with: entity_manager_lib,
        include_directories: test_include_dir,
    ),
)

test(
    'test_system_configuration',
    executable(
        'test_system_configuration',
        'test_system_configuration.cpp',
        cpp_args: test_boost_args,
        dependencies: [
            boost,
            gtest,
            nlohmann_json_dep,
            phosphor_logging_dep,
            sdbusplus,
        ],
        link_with: entity_manager_lib,
        include_directories: test_include_dir,
    ),
)
