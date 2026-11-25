nvme_utils_lib = static_library(
    'nvme_device_utils',
    'nvme_device_utils.cpp',
    cpp_args: cpp_args,
    dependencies: [boost, nlohmann_json_dep],
)

cpp_args_nvme = cpp_args

executable(
    'nvme-device',
    'nvme_device.cpp',
    'main.cpp',
    '../entity_manager/power_status_monitor.cpp',
    cpp_args: cpp_args_nvme,
    dependencies: [
        boost,
        i2c,
        nlohmann_json_dep,
        phosphor_dbus_interfaces_dep,
        phosphor_logging_dep,
        sdbusplus,
        threads,
        valijson,
    ],
    link_with: [utils_lib, nvme_utils_lib],
    install: true,
    install_dir: installdir,
)
