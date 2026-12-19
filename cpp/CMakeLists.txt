cmake_minimum_required(VERSION 3.21)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION" STREAMFIND_PROJECT_VERSION)
string(STRIP "${STREAMFIND_PROJECT_VERSION}" STREAMFIND_PROJECT_VERSION)
if(NOT STREAMFIND_PROJECT_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
    message(FATAL_ERROR "../VERSION is missing or invalid")
endif()
project(streamfind_cpp VERSION ${STREAMFIND_PROJECT_VERSION} LANGUAGES C CXX)
if(WIN32)
    enable_language(RC)
endif()
include(CMakePackageConfigHelpers)

if(UNIX AND NOT APPLE)
    # Runtime executables and shared libraries are packaged together under
    # bin/. Resolve package-local dependencies relative to each executable so
    # service startup works independently of the caller's LD_LIBRARY_PATH.
    set(CMAKE_INSTALL_RPATH "$ORIGIN")
endif()

option(STREAMFIND_BUILD_TESTS "Build native tests" ON)
if(DEFINED ENV{STREAMFIND_EXAMPLE_DATA_ROOT} AND NOT "$ENV{STREAMFIND_EXAMPLE_DATA_ROOT}" STREQUAL "")
    get_filename_component(_streamfind_data_root "$ENV{STREAMFIND_EXAMPLE_DATA_ROOT}" DIRECTORY)
elseif(DEFINED ENV{STREAMFIND_HOME} AND NOT "$ENV{STREAMFIND_HOME}" STREQUAL "")
    set(_streamfind_data_root "$ENV{STREAMFIND_HOME}/streamfind.data")
elseif(WIN32)
    set(_streamfind_data_root "$ENV{USERPROFILE}/.streamfind/streamfind.data")
else()
    set(_streamfind_data_root "$ENV{HOME}/.streamfind/streamfind.data")
endif()
set(STREAMFIND_DATA_ROOT "${_streamfind_data_root}" CACHE PATH
    "User-managed streamfind.data repository used by official tests")
option(STREAMFIND_BUILD_SHARED "Build shared native libraries" OFF)
option(STREAMFIND_STATIC_MSVC_RUNTIME "Link the MSVC runtime statically" OFF)
option(STREAMFIND_INSTALL_PLUGIN_DEVELOPMENT_KIT
    "Install SDK headers, libraries, tools, and CMake package files" OFF)
set(STREAMFIND_APP_DIR "" CACHE PATH "Built frontend directory to package")
set(STREAMFIND_MINGW_RUNTIME_DIR "" CACHE PATH
    "MinGW runtime directory to package for Windows releases")


if(MSVC AND STREAMFIND_STATIC_MSVC_RUNTIME)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
        CACHE STRING "MSVC runtime library" FORCE)
endif()
if(STREAMFIND_BUILD_SHARED)
    set(STREAMFIND_CPP_LIBRARY_TYPE SHARED)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib")
else()
    set(STREAMFIND_CPP_LIBRARY_TYPE STATIC)
endif()

if(STREAMFIND_BUILD_TESTS)
    enable_testing()
endif()

include(${CMAKE_CURRENT_SOURCE_DIR}/core/cmake/streamfind_dependencies.cmake)
# Arrow probes optional package configs before trying its other discovery methods.
find_package(Arrow CONFIG REQUIRED QUIET)
if(NOT WIN32)
    # Ubuntu's static Arrow package keeps Abseil's time symbols outside the
    # bundled dependency archive. Link the imported target explicitly so Linux
    # consumers resolve the same Arrow dependency closure as Windows.
    find_package(absl CONFIG REQUIRED)
endif()
include(${CMAKE_CURRENT_SOURCE_DIR}/core/cmake/streamfind_openbabel.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/streamfind_cpp_library.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/streamfind_semantic_catalogue.cmake)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/streamfind_plugin_validation.cmake)
streamfind_configure_dependencies(${CMAKE_CURRENT_SOURCE_DIR}/vendor)
streamfind_add_openbabel(${CMAKE_CURRENT_SOURCE_DIR}/vendor)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/vendor/isospec EXCLUDE_FROM_ALL)

add_library(streamfind_openbabel_runtime SHARED
    core/src/vendors/openbabel/openbabel_c_api.cpp)
set_target_properties(streamfind_openbabel_runtime PROPERTIES
    OUTPUT_NAME "openbabel_streamfind"
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON)
if(WIN32)
    set_target_properties(streamfind_openbabel_runtime PROPERTIES PREFIX "")
endif()
target_compile_definitions(streamfind_openbabel_runtime PRIVATE
    streamfind_OPENBABEL_BUILD_DLL
    NOMINMAX)
target_include_directories(streamfind_openbabel_runtime PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/core/src/vendors/openbabel"
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/pugixml-1.14/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/openbabel/openbabel-3-2-0/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/simdutf")
target_link_libraries(streamfind_openbabel_runtime PRIVATE streamfind::openbabel)
if(WIN32)
    # Keep the development runtime in the same single bin directory used by
    # installed packages; plugin post-build hooks do not run when only this
    # target changes.
    set(_streamfind_openbabel_dev_dir "${CMAKE_BINARY_DIR}/bin")
    add_custom_command(TARGET streamfind_openbabel_runtime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory
            "${_streamfind_openbabel_dev_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:streamfind_openbabel_runtime>"
            "${_streamfind_openbabel_dev_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_directory
            "${STREAMFIND_OPENBABEL_DATA_DIR}"
            "${_streamfind_openbabel_dev_dir}/data/openbabel")
    if(MINGW)
        if(NOT STREAMFIND_MINGW_RUNTIME_DIR)
            get_filename_component(STREAMFIND_MINGW_RUNTIME_DIR
                "${CMAKE_CXX_COMPILER}" DIRECTORY)
        endif()
        set(_streamfind_mingw_dev_dir "${CMAKE_BINARY_DIR}/bin")
        foreach(_mingw_runtime IN ITEMS
            libgcc_s_seh-1.dll
            libstdc++-6.dll
            libwinpthread-1.dll)
            if(NOT EXISTS "${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}")
                message(FATAL_ERROR
                    "Required MinGW runtime is missing: ${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}")
            endif()
            add_custom_command(TARGET streamfind_openbabel_runtime POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory
                    "${_streamfind_mingw_dev_dir}"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}"
                    "${_streamfind_mingw_dev_dir}")
        endforeach()
    endif()
endif()
if(MSVC)
    target_link_options(streamfind_openbabel_runtime PRIVATE
        "/WHOLEARCHIVE:$<TARGET_FILE:streamfind_openbabel>")
elseif(UNIX OR MINGW)
    target_link_options(streamfind_openbabel_runtime PRIVATE
        "-Wl,--whole-archive"
        "$<TARGET_FILE:streamfind_openbabel>"
        "-Wl,--no-whole-archive")
endif()

# Keep the internal DuckDB imported target out of the installed export set.
# Consumers receive a package-facing interface that resolves to the installed
# import library instead of the build-time target name.
add_library(streamfind_duckdb_runtime INTERFACE)
if(STREAMFIND_DUCKDB_STATIC_LIBRARIES)
    if(STREAMFIND_INSTALL_PLUGIN_DEVELOPMENT_KIT)
        set(STREAMFIND_DUCKDB_INSTALL_ROOT "$<INSTALL_PREFIX>/sdk/native/lib")
    else()
        set(STREAMFIND_DUCKDB_INSTALL_ROOT "$<INSTALL_PREFIX>/bin")
    endif()
    set(STREAMFIND_DUCKDB_INSTALL_LINKS
        "${STREAMFIND_DUCKDB_INSTALL_ROOT}/${CMAKE_STATIC_LIBRARY_PREFIX}duckdb_static${CMAKE_STATIC_LIBRARY_SUFFIX}")
    foreach(_duckdb_archive IN LISTS STREAMFIND_DUCKDB_STATIC_LIBRARIES)
        get_filename_component(_duckdb_archive_name "${_duckdb_archive}" NAME)
        list(APPEND STREAMFIND_DUCKDB_INSTALL_LINKS "${STREAMFIND_DUCKDB_INSTALL_ROOT}/${_duckdb_archive_name}")
    endforeach()
    target_link_libraries(streamfind_duckdb_runtime INTERFACE
        $<BUILD_INTERFACE:streamfind::duckdb>
        $<INSTALL_INTERFACE:-Wl,--start-group>
        $<INSTALL_INTERFACE:${STREAMFIND_DUCKDB_INSTALL_LINKS}>
        $<INSTALL_INTERFACE:-Wl,--end-group>
        $<INSTALL_INTERFACE:-pthread>
        $<INSTALL_INTERFACE:${CMAKE_DL_LIBS}>
    )
else()
    if(STREAMFIND_INSTALL_PLUGIN_DEVELOPMENT_KIT)
        set(STREAMFIND_DUCKDB_INSTALL_LINK "$<INSTALL_PREFIX>/sdk/native/lib/duckdb.lib")
    else()
        set(STREAMFIND_DUCKDB_INSTALL_LINK "$<INSTALL_PREFIX>/bin/duckdb.dll")
    endif()
    target_link_libraries(streamfind_duckdb_runtime INTERFACE
        $<BUILD_INTERFACE:streamfind::duckdb>
        $<INSTALL_INTERFACE:$<IF:$<PLATFORM_ID:Windows>,
            ${STREAMFIND_DUCKDB_INSTALL_LINK},
            $<IF:$<PLATFORM_ID:Darwin>,
                $<INSTALL_PREFIX>/bin/libduckdb.dylib,
                $<INSTALL_PREFIX>/bin/libduckdb.so
            >
        >>
    )
endif()
add_library(streamfind::duckdb_runtime ALIAS streamfind_duckdb_runtime)

set(STREAMFIND_SEMANTIC_DIR "${CMAKE_BINARY_DIR}/semantic_catalogue")
file(MAKE_DIRECTORY "${STREAMFIND_SEMANTIC_DIR}")
set(STREAMFIND_CORE_SEMANTIC_DIR "${STREAMFIND_SEMANTIC_DIR}/core")
streamfind_add_core_semantic_catalogue(
    streamfind_core_catalogue
    "${CMAKE_CURRENT_SOURCE_DIR}/core/semantic"
    "${STREAMFIND_CORE_SEMANTIC_DIR}")


# Version single-source-of-truth: project(VERSION) drives a generated
# src/version.cpp so the library, the MCP server, and the release archives all
# report the same version.
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/core/src/version.cpp.in
    ${CMAKE_CURRENT_BINARY_DIR}/generated/version.cpp
    @ONLY
)

function(streamfind_add_windows_version_resource target executable_name description)
    if(NOT WIN32)
        return()
    endif()
    string(REPLACE "." "," STREAMFIND_VERSION_RESOURCE_NUMBERS "${PROJECT_VERSION}")
    set(STREAMFIND_VERSION_RESOURCE_NUMBERS "${STREAMFIND_VERSION_RESOURCE_NUMBERS},0")
    set(STREAMFIND_VERSION_RESOURCE_DESCRIPTION "${description}")
    set(STREAMFIND_VERSION_RESOURCE_FILENAME "${executable_name}")
    set(_resource_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/resources")
    file(MAKE_DIRECTORY "${_resource_dir}")
    set(_resource_file "${_resource_dir}/${target}-version.rc")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/streamfind-version.rc.in"
        "${_resource_file}"
        @ONLY)
    set(STREAMFIND_LONG_PATH_MANIFEST_PATH
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/streamfind-long-path.manifest")
    file(TO_CMAKE_PATH "${STREAMFIND_LONG_PATH_MANIFEST_PATH}"
        STREAMFIND_LONG_PATH_MANIFEST_PATH)
    set(_manifest_resource_file "${_resource_dir}/${target}-long-path.rc")
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/streamfind-long-path.rc.in"
        "${_manifest_resource_file}"
        @ONLY)
    target_sources(${target} PRIVATE "${_resource_file}" "${_manifest_resource_file}")
endfunction()

set(STREAMFIND_CORE_SOURCES
    ${CMAKE_CURRENT_BINARY_DIR}/generated/version.cpp
    core/src/api.cpp
    core/src/project.cpp
    core/src/workflow_subgraph.cpp
    core/src/project_schema.cpp
    core/src/project_database.cpp
    core/src/fingerprint.cpp
    core/src/mcp.cpp
    core/src/catalogue.cpp
    core/src/catalogue_binding.cpp
    core/src/project_table_store.cpp
    core/src/data_proxy_protocol.cpp
    core/src/data_proxy_output_sink.cpp
    core/src/result_table_schema.cpp
    core/src/service_runtime_client.cpp
    core/src/service_configuration.cpp
    core/src/service_port.cpp
    core/src/operations/operations.cpp
    core/src/operations/numeric_operations.cpp
    core/src/numeric/prepare.cpp
    core/src/numeric/grid.cpp
    core/src/numeric/interpolation.cpp
    core/src/numeric/replicates.cpp
    core/src/numeric/summary.cpp
    core/src/numeric/baseline.cpp
    core/src/numeric/peaks.cpp
    core/src/numeric/noise.cpp
    core/src/numeric/peak_width.cpp
    core/src/numeric/matching.cpp
    core/src/numeric/integration.cpp
    core/src/numeric/inverse_linear_fit.cpp
    core/src/numeric/extrema.cpp
    core/src/plugin_loader.cpp
    core/src/plugin_configuration.cpp
    core/src/plugin_registry.cpp
    core/src/plugin_lockfile.cpp
    core/src/vendor_runtime.cpp
    service/src/service_discovery.cpp
    service/src/worker_supervisor.cpp
    service/src/worker_handle_broker.cpp
    core/src/vendors/openbabel/openbabel_adapter.cpp
)

add_library(streamfind_cpp_core ${STREAMFIND_CPP_LIBRARY_TYPE} ${STREAMFIND_CORE_SOURCES})
if(STREAMFIND_BUILD_SHARED)
    target_compile_definitions(streamfind_cpp_core PRIVATE STREAMFIND_CORE_BUILDING_SHARED)
endif()

if(WIN32)
    target_link_libraries(streamfind_cpp_core PUBLIC ws2_32)
endif()

add_library(streamfind::cpp_core ALIAS streamfind_cpp_core)
add_custom_target(streamfind_framework)
add_dependencies(streamfind_framework streamfind_cpp_core)

set_target_properties(streamfind_cpp_core PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    POSITION_INDEPENDENT_CODE ON
    EXPORT_NAME core
)

# Compile-time install prefix so the catalogue search chain can resolve the
# installed core data directory when STREAMFIND_CATALOGUE is unset.
target_compile_definitions(streamfind_cpp_core PRIVATE
    STREAMFIND_INSTALL_PREFIX="${CMAKE_INSTALL_PREFIX}"
    STREAMFIND_FRAMEWORK_VERSION=\"${PROJECT_VERSION}\"
)

target_compile_features(streamfind_cpp_core PUBLIC cxx_std_20)

target_link_libraries(streamfind_cpp_core
    PUBLIC
        streamfind::duckdb_runtime
        streamfind::zlib
        Arrow::arrow_static
)
if(NOT WIN32)
    target_link_libraries(streamfind_cpp_core PUBLIC absl::time absl::bad_optional_access)
endif()
if(NOT WIN32)
    target_link_libraries(streamfind_cpp_core PRIVATE streamfind_openbabel_runtime)
endif()

target_include_directories(streamfind_cpp_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/core/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/sdk/include>
        $<INSTALL_INTERFACE:sdk/native/include>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/vendor>
    PRIVATE
        service/include
)

if(STREAMFIND_BUILD_SHARED)
    target_compile_definitions(streamfind_cpp_core INTERFACE STREAMFIND_CORE_USING_SHARED)
endif()

if(STREAMFIND_INSTALL_PLUGIN_DEVELOPMENT_KIT)
    install(
        TARGETS streamfind_cpp_core
        EXPORT streamfind-cpp-targets
        ARCHIVE DESTINATION sdk/native/lib
        LIBRARY DESTINATION sdk/native/lib
        RUNTIME DESTINATION sdk/native/bin
    )
    install(
        TARGETS streamfind_zlib
        EXPORT streamfind-cpp-targets
        ARCHIVE DESTINATION sdk/native/lib
        LIBRARY DESTINATION sdk/native/lib
        RUNTIME DESTINATION sdk/native/bin
    )
    install(FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/vendor/zlib/zlib-develop/zlib.h"
        "${CMAKE_CURRENT_SOURCE_DIR}/vendor/zlib/zlib-develop/zconf.h"
        DESTINATION sdk/native/include)
    install(
        TARGETS streamfind_inchi streamfind_openbabel
        EXPORT streamfind-cpp-targets
        ARCHIVE DESTINATION sdk/native/lib
        LIBRARY DESTINATION sdk/native/lib
        RUNTIME DESTINATION sdk/native/bin
    )
endif()
install(TARGETS streamfind_openbabel_runtime
    EXPORT streamfind-cpp-targets
    RUNTIME DESTINATION bin
    LIBRARY DESTINATION bin)
if(STREAMFIND_INSTALL_PLUGIN_DEVELOPMENT_KIT)
    install(TARGETS streamfind_openbabel_runtime
        ARCHIVE DESTINATION sdk/native/lib
        LIBRARY DESTINATION sdk/native/lib)
endif()
install(DIRECTORY "${STREAMFIND_OPENBABEL_DATA_DIR}/"
    DESTINATION bin/data/openbabel)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/vendor/openbabel/openbabel-3-2-0/COPYING"
    DESTINATION licenses RENAME openbabel-COPYING.txt)

if(STREAMFIND_INSTALL_PLUGIN_DEVELOPMENT_KIT)
    install(DIRECTORY core/include/ DESTINATION sdk/native/include)
    install(DIRECTORY sdk/include/ DESTINATION sdk/native/include)
    install(FILES vendor/nlohmann/json.hpp DESTINATION sdk/native/include/nlohmann)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../frontend/packages/viewer-sdk")
        install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../frontend/packages/viewer-sdk/"
            DESTINATION sdk/viewer/@streamfind/viewer-sdk)
    endif()
endif()

install(
    FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/../NOTICE.md"
    DESTINATION .
)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/vendor/duckdb/LICENSE"
    DESTINATION licenses RENAME duckdb-LICENSE.txt)

if(STREAMFIND_INSTALL_PLUGIN_DEVELOPMENT_KIT)
    install(TARGETS streamfind_duckdb_runtime EXPORT streamfind-cpp-targets)
endif()
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/vendor/zlib/zlib-develop/LICENSE"
    DESTINATION licenses RENAME zlib-LICENSE.txt)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/vendor/pugixml-1.14/LICENSE"
    DESTINATION licenses RENAME pugixml-LICENSE.txt)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/vendor/simdutf/LICENSE"
    DESTINATION licenses RENAME simdutf-LICENSE.txt)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/vendor/nlohmann/LICENSE"
    DESTINATION licenses RENAME nlohmann-json-LICENSE.txt)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/vendor/json-schema-validator/LICENSE"
    DESTINATION licenses RENAME json-schema-validator-LICENSE.txt)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/vendor/open62541/LICENSE"
    DESTINATION licenses RENAME open62541-LICENSE.txt)

if(STREAMFIND_INSTALL_PLUGIN_DEVELOPMENT_KIT)
    file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/sdk/include/streamfind/plugin_abi.h"
        STREAMFIND_PLUGIN_ABI_DEFINITIONS
        REGEX "STREAMFIND_PLUGIN_ABI_(MAJOR|MINOR) +=" )
    foreach(_abi_definition IN LISTS STREAMFIND_PLUGIN_ABI_DEFINITIONS)
        if(_abi_definition MATCHES "STREAMFIND_PLUGIN_ABI_(MAJOR|MINOR) += +([0-9]+)")
            set("STREAMFIND_PLUGIN_ABI_${CMAKE_MATCH_1}" "${CMAKE_MATCH_2}")
        endif()
    endforeach()
    if(WIN32 AND CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(STREAMFIND_SDK_ARCHITECTURE "windows-x86_64")
    elseif(UNIX AND CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(STREAMFIND_SDK_ARCHITECTURE "linux-x86_64")
    else()
        set(STREAMFIND_SDK_ARCHITECTURE "${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}")
    endif()
    if(WIN32 AND MINGW)
        set(STREAMFIND_SDK_COMPILER "mingw-ucrt64-gcc")
        set(STREAMFIND_SDK_RUNTIME_PROFILE "ucrt64")
    elseif(UNIX)
        set(STREAMFIND_SDK_COMPILER "gnu-gcc")
        set(STREAMFIND_SDK_RUNTIME_PROFILE "glibc")
    else()
        set(STREAMFIND_SDK_COMPILER "${CMAKE_CXX_COMPILER_ID}")
        set(STREAMFIND_SDK_RUNTIME_PROFILE "${CMAKE_SYSTEM_NAME}")
    endif()
    configure_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk-manifest.json.in"
        "${CMAKE_CURRENT_BINARY_DIR}/sdk-manifest.json"
        @ONLY)
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/sdk-manifest.json"
        DESTINATION sdk/native)
    install(
        EXPORT streamfind-cpp-targets
        FILE streamfind-cpp-targets.cmake
        NAMESPACE streamfind::
        DESTINATION sdk/native/cmake/streamfind
    )
    configure_package_config_file(
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake/streamfindConfig.cmake.in"
        "${CMAKE_CURRENT_BINARY_DIR}/streamfindConfig.cmake"
        INSTALL_DESTINATION sdk/native/cmake/streamfind
    )
    write_basic_package_version_file(
        "${CMAKE_CURRENT_BINARY_DIR}/streamfindConfigVersion.cmake"
        VERSION "${PROJECT_VERSION}"
        COMPATIBILITY SameMajorVersion
    )
    install(FILES
        "${CMAKE_CURRENT_BINARY_DIR}/streamfindConfig.cmake"
        "${CMAKE_CURRENT_BINARY_DIR}/streamfindConfigVersion.cmake"
        "${CMAKE_CURRENT_SOURCE_DIR}/sdk/cmake/streamfindAddPlugin.cmake"
        DESTINATION sdk/native/cmake/streamfind
    )
endif()

# The standalone dispatcher is shipped with both runtime and developer-kit
# packages. Provisioning is release-distributed and must work without a source
# checkout, so these files are not conditional on SDK installation.
install(FILES
    "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/release/dev/streamfindProvisioning.psm1"
    "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/release/dev/streamfind-dev-setup.ps1"
    "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/release/dev/toolchains.lock.json"
    "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/release/dev/setup-manifest.json"
    DESTINATION dev)

if(STREAMFIND_DUCKDB_RUNTIME AND EXISTS "${STREAMFIND_DUCKDB_RUNTIME}")
    install(FILES "${STREAMFIND_DUCKDB_RUNTIME}" DESTINATION bin)
endif()

if(STREAMFIND_INSTALL_PLUGIN_DEVELOPMENT_KIT AND STREAMFIND_DUCKDB_STATIC_LIBRARIES)
    install(FILES ${STREAMFIND_DUCKDB_STATIC_LIBRARIES} DESTINATION sdk/native/lib)
    install(DIRECTORY "${STREAMFIND_DUCKDB_INCLUDE_DIR}/" DESTINATION sdk/native/include)
endif()

if(MINGW AND WIN32)
    if(NOT STREAMFIND_MINGW_RUNTIME_DIR)
        get_filename_component(STREAMFIND_MINGW_RUNTIME_DIR
            "${CMAKE_CXX_COMPILER}" DIRECTORY)
    endif()
    foreach(_mingw_runtime IN ITEMS
        libgcc_s_seh-1.dll
        libstdc++-6.dll
        libwinpthread-1.dll)
        set(_mingw_runtime_path
            "${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}")
        if(NOT EXISTS "${_mingw_runtime_path}")
            message(FATAL_ERROR
                "Required MinGW runtime is missing: ${_mingw_runtime_path}")
        endif()
        install(FILES "${_mingw_runtime_path}" DESTINATION bin)
    endforeach()
endif()

if(STREAMFIND_INSTALL_PLUGIN_DEVELOPMENT_KIT AND STREAMFIND_DUCKDB_IMPORT_LIBRARY AND EXISTS "${STREAMFIND_DUCKDB_IMPORT_LIBRARY}")
    install(FILES "${STREAMFIND_DUCKDB_IMPORT_LIBRARY}" DESTINATION sdk/native/lib)
endif()

# catalogue.duckdb is a required installation artifact (the runtime knowledge
# base of the MCP servers); install it in the package core directory.
install(FILES "${STREAMFIND_SEMANTIC_DIR}/catalogue.duckdb" DESTINATION core)
install(FILES "${STREAMFIND_CORE_SEMANTIC_DIR}/catalogue.duckdb" DESTINATION core RENAME core-catalogue.duckdb)
install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/core/semantic/"
    DESTINATION core/ontology)

add_subdirectory(sdk)
add_dependencies(streamfind_framework streamfind_cpp_sdk)
add_subdirectory(plugins)
streamfind_add_aggregate_semantic_catalogue(
    streamfind_aggregate_catalogue
    "${CMAKE_CURRENT_SOURCE_DIR}/core/semantic"
    "${STREAMFIND_SEMANTIC_DIR}"
    ${STREAMFIND_PLUGIN_SEMANTIC_DIRS})
add_dependencies(streamfind_aggregate_catalogue
    streamfind_core_catalogue
    ${STREAMFIND_PLUGIN_TARGETS})
add_custom_target(streamfind_plugins ALL)
add_dependencies(streamfind_plugins ${STREAMFIND_PLUGIN_TARGETS})

if(STREAMFIND_BUILD_TESTS)
    enable_testing()
    if(NOT EXISTS "${STREAMFIND_DATA_ROOT}/data")
        message(FATAL_ERROR
            "Official tests require streamfind.data at ${STREAMFIND_DATA_ROOT}. Run 'sfdev setup --components data' or set STREAMFIND_EXAMPLE_DATA_ROOT to its data directory.")
    endif()
    add_subdirectory(core/tests)
    add_executable(streamfind_workflow_demo_discovery_contract
        core/tests/unit/workflow_demo_discovery_contract.cpp
        service/src/workflow_demo_discovery.cpp)
    target_include_directories(streamfind_workflow_demo_discovery_contract PRIVATE
        service/include)
    target_compile_definitions(streamfind_workflow_demo_discovery_contract PRIVATE
        STREAMFIND_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
    add_test(NAME streamfind_workflow_demo_discovery_contract
        COMMAND streamfind_workflow_demo_discovery_contract)
    set_tests_properties(streamfind_workflow_demo_discovery_contract
        PROPERTIES LABELS "framework;service")
    add_dependencies(streamfind_workflow_result_table_contract streamfind_aggregate_catalogue)
    if(TARGET streamfind_mass_spec_project_isolation_contract)
        add_dependencies(streamfind_mass_spec_project_isolation_contract streamfind_aggregate_catalogue)
    endif()
    if(TARGET streamfind_mass_spec_mcp_discovery_contract)
        add_dependencies(streamfind_mass_spec_mcp_discovery_contract streamfind_aggregate_catalogue)
    endif()
endif()

add_executable(streamfind_mcp
    core/src/streamfind-mcp.cpp
    dev/src/command_protocol.cpp)
add_dependencies(streamfind_mcp streamfind_aggregate_catalogue streamfind_cpp_sdk
    streamfind_plugins)
target_link_libraries(streamfind_mcp PRIVATE streamfind::cpp_core streamfind::cpp_sdk)
target_include_directories(streamfind_mcp PRIVATE service/include dev/include)
set_target_properties(streamfind_mcp PROPERTIES OUTPUT_NAME streamfind-mcp)
streamfind_add_windows_version_resource(streamfind_mcp "streamfind-mcp.exe" "streamfind MCP server")
set(STREAMFIND_ENABLED_PLUGINS_JSON)
foreach(_plugin_plugin IN LISTS STREAMFIND_PLUGIN_DOMAINS)
    if(STREAMFIND_ENABLED_PLUGINS_JSON)
        string(APPEND STREAMFIND_ENABLED_PLUGINS_JSON ", ")
    endif()
    string(APPEND STREAMFIND_ENABLED_PLUGINS_JSON "\"native.plugin.${_plugin_plugin}\"")
endforeach()
set(STREAMFIND_ENABLED_VIEWERS_JSON
    "\"native.viewer.mass_spec.mrm_calibration_models_result.mrm_calibration\", \"native.viewer.mass_spec.mrm_calibration_observations_result.mrm_calibration\", \"native.viewer.mass_spec.chromatogram_peaks_result.chromatogram_peaks_viewer\", \"native.viewer.mass_spec.chromatograms_result.chromatograms_result_viewer\", \"native.viewer.mass_spec.eic_result.eic_result_explorer\", \"native.viewer.mass_spec.features_result.feature_inspector\", \"native.viewer.mass_spec.find_features_debug_result.find_features_debug_viewer\", \"native.viewer.mass_spec.internal_standards_result.suspects_explorer\", \"native.viewer.mass_spec.mrm_quantification_result.quantification_viewer\", \"native.viewer.mass_spec.suspect_targets_result.suspect_targets_viewer\", \"native.viewer.mass_spec.suspects_result.suspects_explorer\", \"native.viewer.mass_spec.tic_result.tic_result_explorer\", \"native.viewer.raman\", \"native.viewer.sensors\", \"native.viewer.statistics\"")
file(GENERATE
    OUTPUT "$<TARGET_FILE_DIR:streamfind_mcp>/streamfind.json"
    CONTENT "{\n  \"server\": {\"port\": 8787, \"automatic_port_fallback\": true},\n  \"worker\": {\"memory_limit_mb\": 0},\n  \"tray\": {\"enabled\": true, \"start_with_app\": true, \"start_with_service\": true, \"status_interval_ms\": 2000, \"notifications\": true},\n  \"plugin_roots\": {\"development\": [], \"deployment\": [\"${CMAKE_BINARY_DIR}/plugins/native\"]},\n  \"viewer_roots\": {\"development\": [], \"deployment\": [\"${CMAKE_BINARY_DIR}/viewers/native\"]},\n  \"enabled_plugins\": [${STREAMFIND_ENABLED_PLUGINS_JSON}],\n  \"enabled_viewers\": [${STREAMFIND_ENABLED_VIEWERS_JSON}]\n}\n")
file(GENERATE
    OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/streamfind-install.json"
    CONTENT "{\n  \"server\": {\"port\": 8787, \"automatic_port_fallback\": true},\n  \"worker\": {\"memory_limit_mb\": 0},\n  \"tray\": {\"enabled\": true, \"start_with_app\": true, \"start_with_service\": true, \"status_interval_ms\": 2000, \"notifications\": true},\n  \"plugin_roots\": {\"development\": [], \"deployment\": [\"../plugins/native\"]},\n  \"viewer_roots\": {\"development\": [], \"deployment\": [\"../viewers/native\"]},\n  \"enabled_plugins\": [${STREAMFIND_ENABLED_PLUGINS_JSON}],\n  \"enabled_viewers\": [${STREAMFIND_ENABLED_VIEWERS_JSON}]\n}\n")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/streamfind-install.json"
    DESTINATION bin RENAME streamfind.json)
add_executable(streamfind_cli
    core/src/streamfind-cli.cpp)
add_dependencies(streamfind_cli streamfind_aggregate_catalogue streamfind_cpp_sdk
    streamfind_plugins)
target_link_libraries(streamfind_cli PRIVATE streamfind::cpp_core streamfind::cpp_sdk)
if(WIN32)
    target_link_libraries(streamfind_cli PRIVATE shell32)
endif()
target_include_directories(streamfind_cli PRIVATE service/include)
set_target_properties(streamfind_cli PROPERTIES OUTPUT_NAME streamfind)
streamfind_add_windows_version_resource(streamfind_cli "streamfind.exe" "streamfind command line")

add_executable(streamfind_dev
    dev/src/main.cpp
    dev/src/command_protocol.cpp
    dev/src/scaffold.cpp
    dev/src/plugin_lifecycle.cpp
    dev/src/viewer_lifecycle.cpp
    dev/src/viewer_development.cpp)
target_include_directories(streamfind_dev PRIVATE
    dev/include
    core/include
    vendor)
set_target_properties(streamfind_dev PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    OUTPUT_NAME streamfind-dev)
streamfind_static_mingw_executable(streamfind_dev)
target_link_libraries(streamfind_dev PRIVATE streamfind::cpp_core)
if(WIN32)
    streamfind_add_windows_version_resource(streamfind_dev "streamfind-dev.exe" "streamfind developer dispatcher")
endif()
if(STREAMFIND_BUILD_TESTS)
    add_executable(streamfind_dev_protocol_contract
        dev/tests/command_protocol_contract.cpp
        dev/src/command_protocol.cpp)
    target_include_directories(streamfind_dev_protocol_contract PRIVATE dev/include core/include vendor)
    set_target_properties(streamfind_dev_protocol_contract PROPERTIES
        CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
    target_link_libraries(streamfind_dev_protocol_contract PRIVATE streamfind::cpp_core)
    add_test(NAME streamfind_dev_protocol_contract COMMAND streamfind_dev_protocol_contract)
    add_test(NAME streamfind_dev_version_contract COMMAND streamfind_dev --version)
    add_test(NAME streamfind_dev_run_contract
        COMMAND streamfind_dev run --program $<TARGET_FILE:streamfind_dev> --json -- --version)
endif()

add_executable(streamfind_service
    service/src/streamfind-service.cpp
    service/src/result_store.cpp
    service/src/workflow_demo_discovery.cpp
    service/src/service_server.cpp
    service/src/service_plugin_runtime.cpp
    service/src/project_runtime_manager.cpp)
add_dependencies(streamfind_service streamfind_aggregate_catalogue streamfind_cpp_sdk
    streamfind_plugins)
target_link_libraries(streamfind_service PRIVATE streamfind::cpp_core streamfind::cpp_sdk)
target_include_directories(streamfind_service PRIVATE
    service/include
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/isospec/src/IsoSpec++")
target_link_libraries(streamfind_service PRIVATE IsoSpec++-static)
if(WIN32)
    target_link_libraries(streamfind_service PRIVATE ws2_32 comdlg32 shell32 ole32)
endif()
set_target_properties(streamfind_service PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
set_target_properties(streamfind_service PROPERTIES OUTPUT_NAME streamfind-server)
streamfind_add_windows_version_resource(streamfind_service "streamfind-server.exe" "streamfind backend service")

# Explicit development-only scale harness. It is excluded from normal builds
# and installation; run it through scripts/dev/cpp/benchmark-result-store.ps1.
add_executable(streamfind_dev_result_store_benchmark EXCLUDE_FROM_ALL
    "${CMAKE_CURRENT_SOURCE_DIR}/../scripts/dev/cpp/benchmark_result_store.cpp"
    service/src/result_store.cpp)
target_link_libraries(streamfind_dev_result_store_benchmark PRIVATE streamfind::cpp_core)
target_include_directories(streamfind_dev_result_store_benchmark PRIVATE service/include)
target_compile_definitions(streamfind_dev_result_store_benchmark PRIVATE
    STREAMFIND_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
set_target_properties(streamfind_dev_result_store_benchmark PROPERTIES
    CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
if(WIN32)
    target_link_libraries(streamfind_dev_result_store_benchmark PRIVATE psapi)
endif()

add_executable(streamfind_worker
    service/src/streamfind-worker.cpp
    service/src/service_plugin_runtime.cpp
    service/src/worker_handle_broker.cpp)
add_dependencies(streamfind_worker streamfind_aggregate_catalogue streamfind_cpp_sdk
    streamfind_plugins)
target_link_libraries(streamfind_worker PRIVATE streamfind::cpp_core streamfind::cpp_sdk)
target_include_directories(streamfind_worker PRIVATE
    service/include
    "${CMAKE_CURRENT_SOURCE_DIR}/vendor/isospec/src/IsoSpec++")
target_link_libraries(streamfind_worker PRIVATE IsoSpec++-static)
if(WIN32)
    target_link_libraries(streamfind_worker PRIVATE ws2_32 comdlg32 shell32 ole32)
endif()
set_target_properties(streamfind_worker PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)
set_target_properties(streamfind_worker PROPERTIES OUTPUT_NAME streamfind-worker)
streamfind_add_windows_version_resource(streamfind_worker "streamfind-worker.exe" "streamfind operation worker")

add_executable(streamfind_tray service/src/streamfind-tray.cpp)
add_dependencies(streamfind_tray streamfind_aggregate_catalogue streamfind_cpp_sdk
    streamfind_plugins)
target_link_libraries(streamfind_tray PRIVATE streamfind::cpp_core streamfind::cpp_sdk)
if(WIN32)
    target_sources(streamfind_tray PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/streamfind-tray.rc")
    target_link_libraries(streamfind_tray PRIVATE shell32 user32)
    set_target_properties(streamfind_tray PROPERTIES WIN32_EXECUTABLE TRUE)
endif()
set_target_properties(streamfind_tray PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON
    OUTPUT_NAME streamfind-tray)
streamfind_add_windows_version_resource(streamfind_tray "streamfind-tray.exe" "streamfind service tray manager")

# The service always launches the worker for operation execution.  Make the
# pair an atomic development/build target so a service cannot be rebuilt while
# an older worker remains silently selected from the build tree.
add_dependencies(streamfind_service streamfind_worker)

if(WIN32)
    add_executable(streamfind_service_host
        service/src/streamfind-service-host.cpp)
    target_sources(streamfind_service_host PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/streamfind-app.rc")
    add_dependencies(streamfind_service_host streamfind_service)
    target_link_libraries(streamfind_service_host PRIVATE streamfind::cpp_core ws2_32 shell32)
    target_include_directories(streamfind_service_host PRIVATE service/include)
    set_target_properties(streamfind_service_host PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON OUTPUT_NAME streamfind-app)
    streamfind_add_windows_version_resource(streamfind_service_host "streamfind-app.exe" "streamfind app launcher")
    streamfind_static_mingw_executable(streamfind_service_host)
else()
    add_executable(streamfind_service_host
        service/src/streamfind-service-launcher.cpp)
    add_dependencies(streamfind_service_host streamfind_service)
    target_link_libraries(streamfind_service_host PRIVATE streamfind::cpp_core)
    target_include_directories(streamfind_service_host PRIVATE service/include)
    set_target_properties(streamfind_service_host PROPERTIES
        CXX_STANDARD 20
        CXX_STANDARD_REQUIRED ON
        OUTPUT_NAME streamfind-app)
endif()
streamfind_static_mingw_executable(streamfind_mcp)
streamfind_static_mingw_executable(streamfind_cli)
streamfind_static_mingw_executable(streamfind_service)
streamfind_static_mingw_executable(streamfind_worker)
streamfind_static_mingw_executable(streamfind_tray)

if(WIN32 AND STREAMFIND_DUCKDB_RUNTIME)
    set(_streamfind_duckdb_build_dir "${CMAKE_BINARY_DIR}/bin")
    file(MAKE_DIRECTORY "${_streamfind_duckdb_build_dir}")
    foreach(_streamfind_host_target IN ITEMS
        streamfind_mcp
        streamfind_cli
        streamfind_dev
        streamfind_service
        streamfind_worker
        streamfind_tray)
        streamfind_stage_arrow_runtime(${_streamfind_host_target})
        add_custom_command(TARGET ${_streamfind_host_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory
                "${_streamfind_duckdb_build_dir}"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${STREAMFIND_DUCKDB_RUNTIME}"
                "${_streamfind_duckdb_build_dir}"
            # Keep the development executable directly runnable as well as
            # launcher-runnable. Windows resolves process-image imports before
            # application code can add the centralized vendor directory.
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${STREAMFIND_DUCKDB_RUNTIME}"
                "$<TARGET_FILE_DIR:${_streamfind_host_target}>")
    endforeach()
    if(MINGW)
        if(NOT STREAMFIND_MINGW_RUNTIME_DIR)
            get_filename_component(STREAMFIND_MINGW_RUNTIME_DIR
                "${CMAKE_CXX_COMPILER}" DIRECTORY)
        endif()
        foreach(_mingw_runtime IN ITEMS
            libgcc_s_seh-1.dll
            libstdc++-6.dll
            libwinpthread-1.dll)
            if(NOT EXISTS "${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}")
                message(FATAL_ERROR
                    "Required MinGW runtime is missing: ${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}")
            endif()
            add_custom_command(TARGET streamfind_mcp POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E make_directory
                    "${CMAKE_BINARY_DIR}/bin"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}"
                    "${CMAKE_BINARY_DIR}/bin"
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}"
                    "$<TARGET_FILE_DIR:streamfind_mcp>")
            add_custom_command(TARGET streamfind_cli POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}"
                    "$<TARGET_FILE_DIR:streamfind_cli>")
            add_custom_command(TARGET streamfind_service POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}"
                    "$<TARGET_FILE_DIR:streamfind_service>")
            add_custom_command(TARGET streamfind_worker POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}"
                    "$<TARGET_FILE_DIR:streamfind_worker>")
            add_custom_command(TARGET streamfind_tray POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}"
                    "$<TARGET_FILE_DIR:streamfind_tray>")
        endforeach()
    endif()
endif()

if(MSVC)
    foreach(_target IN ITEMS
        streamfind_mcp
        streamfind_cli
        streamfind_dev
        streamfind_service
        streamfind_worker
        streamfind_tray
        streamfind_mass_spec_plugin
        streamfind_raman_plugin
        streamfind_sensors_plugin)
        if(TARGET ${_target})
            target_link_options(${_target} PRIVATE "/DELAYLOAD:duckdb.dll")
            target_link_libraries(${_target} PRIVATE delayimp)
        endif()
    endforeach()
endif()

# Native runtime libraries are installed once under bin and are resolved by
# the package-relative runtime path before delayed imports or plugins load.
install(
    TARGETS streamfind_mcp
    RUNTIME DESTINATION bin
)
install(TARGETS streamfind_cli streamfind_dev RUNTIME DESTINATION bin)
install(TARGETS streamfind_service RUNTIME DESTINATION bin)
install(TARGETS streamfind_worker RUNTIME DESTINATION bin)
install(TARGETS streamfind_tray RUNTIME DESTINATION bin)
if(WIN32)
    install(TARGETS streamfind_service_host
        RUNTIME DESTINATION bin)
else()
    install(TARGETS streamfind_service_host
        RUNTIME DESTINATION bin)
endif()
if(STREAMFIND_APP_DIR AND EXISTS "${STREAMFIND_APP_DIR}")
    install(DIRECTORY "${STREAMFIND_APP_DIR}/" DESTINATION app
        PATTERN viewers EXCLUDE)
    if(EXISTS "${STREAMFIND_APP_DIR}/viewers")
        install(DIRECTORY "${STREAMFIND_APP_DIR}/viewers/" DESTINATION viewers)
    endif()
endif()

# cached defaults CPack::Configure writes into CPackConfig.cmake.
set(CPACK_PACKAGE_NAME "streamfind-core-cpp")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
if(WIN32)
    set(CPACK_GENERATOR "ZIP")
    set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}-${PROJECT_VERSION}-Windows-x86_64")
else()
    set(CPACK_GENERATOR "TGZ")
    set(CPACK_PACKAGE_FILE_NAME "${CPACK_PACKAGE_NAME}-${PROJECT_VERSION}-Linux-${CMAKE_SYSTEM_PROCESSOR}")
endif()
include(CPack)
# Dev-tree catalogue: keep catalogue.duckdb next to the built MCP server so the
# search chain (env -> next-to-binary -> install data dir) resolves in builds.
add_custom_command(TARGET streamfind_mcp POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${STREAMFIND_SEMANTIC_DIR}/catalogue.duckdb"
        "$<TARGET_FILE_DIR:streamfind_mcp>"
)
if(STREAMFIND_DUCKDB_RUNTIME)
    add_custom_command(TARGET streamfind_service POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${STREAMFIND_SEMANTIC_DIR}/catalogue.duckdb"
            "$<TARGET_FILE_DIR:streamfind_service>"
        COMMENT "Staging streamfind_service runtime dependencies"
    )
else()
    add_custom_command(TARGET streamfind_service POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${STREAMFIND_SEMANTIC_DIR}/catalogue.duckdb"
            "$<TARGET_FILE_DIR:streamfind_service>"
        COMMENT "Staging streamfind_service runtime dependencies"
    )
endif()
