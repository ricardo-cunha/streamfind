add_compile_definitions(
    STREAMFIND_TEST_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/../../.."
)

add_executable(streamfind_numeric_series_contract unit/numeric_series_contract.cpp)
target_link_libraries(streamfind_numeric_series_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_numeric_series_contract COMMAND streamfind_numeric_series_contract)
set_tests_properties(streamfind_numeric_series_contract PROPERTIES LABELS "framework")

add_executable(streamfind_project_lifecycle_contract unit/project_lifecycle_contract.cpp)
target_link_libraries(streamfind_project_lifecycle_contract PRIVATE streamfind::cpp_core)
file(TO_CMAKE_PATH "${CMAKE_BINARY_DIR}/semantic_catalogue/catalogue.json" STREAMFIND_TEST_CATALOGUE_PATH)
target_compile_definitions(streamfind_project_lifecycle_contract PRIVATE
    STREAMFIND_TEST_CATALOGUE_PATH="${STREAMFIND_TEST_CATALOGUE_PATH}")
add_test(NAME streamfind_project_lifecycle_contract COMMAND streamfind_project_lifecycle_contract)
set_tests_properties(streamfind_project_lifecycle_contract PROPERTIES LABELS "framework")

add_executable(streamfind_workflow_logic_contract unit/workflow_logic_contract.cpp)
target_link_libraries(streamfind_workflow_logic_contract PRIVATE streamfind::cpp_core)
add_dependencies(streamfind_workflow_logic_contract streamfind_aggregate_catalogue)
target_compile_definitions(streamfind_workflow_logic_contract PRIVATE
    STREAMFIND_CATALOGUE_PATH="${STREAMFIND_SEMANTIC_DIR}/catalogue.duckdb")
add_test(NAME streamfind_workflow_logic_contract COMMAND streamfind_workflow_logic_contract)
set_tests_properties(streamfind_workflow_logic_contract PROPERTIES
    LABELS "framework"
    ENVIRONMENT "STREAMFIND_CATALOGUE=${STREAMFIND_SEMANTIC_DIR}/catalogue.duckdb")

add_executable(streamfind_workflow_subgraph_contract unit/workflow_subgraph_contract.cpp)
target_link_libraries(streamfind_workflow_subgraph_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_workflow_subgraph_contract COMMAND streamfind_workflow_subgraph_contract)
set_tests_properties(streamfind_workflow_subgraph_contract PROPERTIES LABELS "framework")

add_executable(streamfind_workflow_conditional_branch_contract
    unit/workflow_conditional_branch_contract.cpp)
target_link_libraries(streamfind_workflow_conditional_branch_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_workflow_conditional_branch_contract
    COMMAND streamfind_workflow_conditional_branch_contract)
set_tests_properties(streamfind_workflow_conditional_branch_contract PROPERTIES
    LABELS "framework" TIMEOUT 60)

add_executable(streamfind_workflow_bounded_iteration_contract
    unit/workflow_bounded_iteration_contract.cpp)
target_link_libraries(streamfind_workflow_bounded_iteration_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_workflow_bounded_iteration_contract
    COMMAND streamfind_workflow_bounded_iteration_contract)
set_tests_properties(streamfind_workflow_bounded_iteration_contract PROPERTIES
    LABELS "framework" TIMEOUT 90)

add_executable(streamfind_scheduler_configuration_contract unit/scheduler_configuration_contract.cpp)
target_link_libraries(streamfind_scheduler_configuration_contract PRIVATE streamfind::cpp_core)
target_include_directories(streamfind_scheduler_configuration_contract PRIVATE ../../service/include)
add_test(NAME streamfind_scheduler_configuration_contract COMMAND streamfind_scheduler_configuration_contract)
set_tests_properties(streamfind_scheduler_configuration_contract PROPERTIES LABELS "framework")

add_executable(streamfind_fingerprint_contract unit/fingerprint_contract.cpp)
target_link_libraries(streamfind_fingerprint_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_fingerprint_contract COMMAND streamfind_fingerprint_contract)
set_tests_properties(streamfind_fingerprint_contract PROPERTIES LABELS "framework")

add_executable(streamfind_data_proxy_protocol_contract unit/data_proxy_protocol_contract.cpp)
target_link_libraries(streamfind_data_proxy_protocol_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_data_proxy_protocol_contract COMMAND streamfind_data_proxy_protocol_contract)
set_tests_properties(streamfind_data_proxy_protocol_contract PROPERTIES LABELS "framework")

add_executable(streamfind_operation_output_contract unit/operation_output_contract.cpp)
target_link_libraries(streamfind_operation_output_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_operation_output_contract COMMAND streamfind_operation_output_contract)
set_tests_properties(streamfind_operation_output_contract PROPERTIES LABELS "framework")

add_executable(streamfind_result_store_arrow_contract
    unit/result_store_arrow_contract.cpp
    ../../service/src/result_store.cpp)
target_link_libraries(streamfind_result_store_arrow_contract PRIVATE streamfind::cpp_core)
target_include_directories(streamfind_result_store_arrow_contract PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../service/include)
add_test(NAME streamfind_result_store_arrow_contract COMMAND streamfind_result_store_arrow_contract)
set_tests_properties(streamfind_result_store_arrow_contract PROPERTIES LABELS "framework")

add_executable(streamfind_plugin_abi_contract unit/plugin_abi_contract.cpp)
target_link_libraries(streamfind_plugin_abi_contract PRIVATE streamfind::cpp_sdk)
add_test(NAME streamfind_plugin_abi_contract COMMAND streamfind_plugin_abi_contract)
set_tests_properties(streamfind_plugin_abi_contract PROPERTIES LABELS "framework")

add_executable(streamfind_abi_type_profile_contract unit/abi_type_profile_contract.cpp)
target_link_libraries(streamfind_abi_type_profile_contract PRIVATE streamfind::cpp_sdk)
add_test(NAME streamfind_abi_type_profile_contract COMMAND streamfind_abi_type_profile_contract)
set_tests_properties(streamfind_abi_type_profile_contract PROPERTIES LABELS "framework")

add_executable(streamfind_plugin_manifest_validation unit/plugin_manifest_validation.cpp)
target_link_libraries(streamfind_plugin_manifest_validation PRIVATE streamfind::cpp_sdk)
add_test(NAME streamfind_plugin_manifest_validation COMMAND streamfind_plugin_manifest_validation)
set_tests_properties(streamfind_plugin_manifest_validation PROPERTIES LABELS "framework")

add_executable(streamfind_plugin_registry_contract unit/plugin_registry_contract.cpp)
target_link_libraries(streamfind_plugin_registry_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_plugin_registry_contract COMMAND streamfind_plugin_registry_contract)
set_tests_properties(streamfind_plugin_registry_contract PROPERTIES LABELS "framework")

add_executable(streamfind_plugin_lockfile_contract unit/plugin_lockfile_contract.cpp)
target_link_libraries(streamfind_plugin_lockfile_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_plugin_lockfile_contract COMMAND streamfind_plugin_lockfile_contract)
set_tests_properties(streamfind_plugin_lockfile_contract PROPERTIES LABELS "framework")

add_executable(streamfind_plugin_catalogue_ownership_contract unit/plugin_catalogue_ownership_contract.cpp)
target_link_libraries(streamfind_plugin_catalogue_ownership_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_plugin_catalogue_ownership_contract COMMAND streamfind_plugin_catalogue_ownership_contract)
set_tests_properties(streamfind_plugin_catalogue_ownership_contract PROPERTIES LABELS "framework")

add_executable(streamfind_plugin_loader_failure_contract unit/plugin_loader_failure_contract.cpp)
target_link_libraries(streamfind_plugin_loader_failure_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_plugin_loader_failure_contract COMMAND streamfind_plugin_loader_failure_contract)
set_tests_properties(streamfind_plugin_loader_failure_contract PROPERTIES LABELS "framework")

add_executable(streamfind_plugin_configuration_validation unit/plugin_configuration_validation.cpp)
target_link_libraries(streamfind_plugin_configuration_validation PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_plugin_configuration_validation COMMAND streamfind_plugin_configuration_validation)
set_tests_properties(streamfind_plugin_configuration_validation PROPERTIES LABELS "framework")

add_executable(streamfind_service_configuration_contract unit/service_configuration_contract.cpp)
target_link_libraries(streamfind_service_configuration_contract PRIVATE streamfind::cpp_core)
target_compile_definitions(streamfind_service_configuration_contract PRIVATE
    STREAMFIND_TEST_CONFIG_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/service")
add_test(NAME streamfind_service_configuration_contract COMMAND streamfind_service_configuration_contract)
set_tests_properties(streamfind_service_configuration_contract PROPERTIES LABELS "framework")

add_executable(streamfind_worker_fixture
    fixtures/worker/worker_fixture.cpp
    ../../service/src/worker_handle_broker.cpp)
target_include_directories(streamfind_worker_fixture PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../vendor
    ${CMAKE_CURRENT_SOURCE_DIR}/../../service/include)
add_executable(streamfind_worker_supervisor_contract unit/worker_supervisor_contract.cpp)
target_link_libraries(streamfind_worker_supervisor_contract PRIVATE streamfind::cpp_core)
target_include_directories(streamfind_worker_supervisor_contract PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../service/include)
add_dependencies(streamfind_worker_supervisor_contract streamfind_worker_fixture)
add_test(NAME streamfind_worker_supervisor_contract
    COMMAND streamfind_worker_supervisor_contract "$<TARGET_FILE:streamfind_worker_fixture>")
set_tests_properties(streamfind_worker_supervisor_contract PROPERTIES LABELS "framework" TIMEOUT 30)

add_executable(streamfind_worker_handle_broker_contract
    unit/worker_handle_broker_contract.cpp
    ../../service/src/worker_handle_broker.cpp)
target_include_directories(streamfind_worker_handle_broker_contract PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../service/include)
add_test(NAME streamfind_worker_handle_broker_contract
    COMMAND streamfind_worker_handle_broker_contract)
set_tests_properties(streamfind_worker_handle_broker_contract PROPERTIES
    LABELS "framework" TIMEOUT 10)

add_executable(streamfind_service_runtime_client_timeout_contract
    unit/service_runtime_client_timeout_contract.cpp)
target_link_libraries(streamfind_service_runtime_client_timeout_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_service_runtime_client_timeout_contract
    COMMAND streamfind_service_runtime_client_timeout_contract)
set_tests_properties(streamfind_service_runtime_client_timeout_contract PROPERTIES
    LABELS "framework" TIMEOUT 10)

add_executable(streamfind_dynamic_plugin_package_contract unit/dynamic_plugin_package_contract.cpp)
target_link_libraries(streamfind_dynamic_plugin_package_contract PRIVATE streamfind::cpp_sdk)

add_executable(streamfind_dynamic_schema_contract unit/dynamic_schema_contract.cpp)
target_link_libraries(streamfind_dynamic_schema_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_dynamic_schema_contract COMMAND streamfind_dynamic_schema_contract)
set_tests_properties(streamfind_dynamic_schema_contract PROPERTIES LABELS "framework")

add_executable(streamfind_table_contract_contract unit/table_contract_contract.cpp)
target_link_libraries(streamfind_table_contract_contract PRIVATE streamfind::cpp_core)
target_compile_definitions(streamfind_table_contract_contract PRIVATE
    STREAMFIND_CATALOGUE_PATH="${STREAMFIND_SEMANTIC_DIR}/catalogue.duckdb"
)
add_test(NAME streamfind_table_contract_contract COMMAND streamfind_table_contract_contract)
set_tests_properties(streamfind_table_contract_contract PROPERTIES LABELS "framework")

add_executable(streamfind_table_column_binding_contract unit/table_column_binding_contract.cpp)
target_link_libraries(streamfind_table_column_binding_contract PRIVATE streamfind::cpp_core)
target_compile_definitions(streamfind_table_column_binding_contract PRIVATE
    STREAMFIND_CATALOGUE_PATH="${STREAMFIND_SEMANTIC_DIR}/catalogue.duckdb"
)
add_test(NAME streamfind_table_column_binding_contract COMMAND streamfind_table_column_binding_contract)
set_tests_properties(streamfind_table_column_binding_contract PROPERTIES LABELS "framework")
add_library(streamfind_stage9_fixture SHARED fixtures/dynamic_plugin.cpp)
target_include_directories(streamfind_stage9_fixture PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../sdk/include)
set_target_properties(streamfind_stage9_fixture PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    CXX_EXTENSIONS OFF
    OUTPUT_NAME streamfind_stage9_fixture
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/stage9-plugin"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/stage9-plugin"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/stage9-plugin")
if(WIN32)
    set_target_properties(streamfind_stage9_fixture PROPERTIES PREFIX "")
    set(STREAMFIND_DYNAMIC_PLATFORM "windows-x86_64")
    set(STREAMFIND_DYNAMIC_LIBRARY "streamfind_stage9_fixture.dll")
else()
    set(STREAMFIND_DYNAMIC_PLATFORM "linux-x86_64")
    set(STREAMFIND_DYNAMIC_LIBRARY "libstreamfind_stage9_fixture.so")
endif()
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/dynamic_plugin.json.in"
    "${CMAKE_CURRENT_BINARY_DIR}/stage9-plugin.json"
    @ONLY)
add_custom_command(TARGET streamfind_stage9_fixture POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_BINARY_DIR}/stage9-plugin.json"
        "$<TARGET_FILE_DIR:streamfind_stage9_fixture>/plugin.json")
add_dependencies(streamfind_dynamic_plugin_package_contract streamfind_stage9_fixture)
target_compile_definitions(streamfind_dynamic_plugin_package_contract PRIVATE
    STREAMFIND_STAGE9_PACKAGE_DIR="${CMAKE_BINARY_DIR}/stage9-plugin")
add_test(NAME streamfind_dynamic_plugin_package_contract COMMAND streamfind_dynamic_plugin_package_contract)
set_tests_properties(streamfind_dynamic_plugin_package_contract PROPERTIES LABELS "framework")

add_executable(streamfind_dynamic_plugin_output_failure_contract unit/dynamic_plugin_output_failure_contract.cpp)
target_link_libraries(streamfind_dynamic_plugin_output_failure_contract PRIVATE streamfind::cpp_sdk)
add_test(NAME streamfind_dynamic_plugin_output_failure_contract COMMAND streamfind_dynamic_plugin_output_failure_contract)
set_tests_properties(streamfind_dynamic_plugin_output_failure_contract PROPERTIES LABELS "framework")

add_executable(streamfind_project_runtime_store_recovery_contract
    ../../service/tests/project_runtime_store_recovery_contract.cpp
    ../../service/src/project_runtime_manager.cpp
    ../../service/src/result_store.cpp
    ../../service/src/worker_supervisor.cpp
    ../../service/src/worker_handle_broker.cpp)
target_link_libraries(streamfind_project_runtime_store_recovery_contract PRIVATE
    streamfind::cpp_core streamfind::cpp_sdk)
target_include_directories(streamfind_project_runtime_store_recovery_contract PRIVATE
    ../../service/include)
target_compile_definitions(streamfind_project_runtime_store_recovery_contract PRIVATE
    STREAMFIND_TEST_PROJECTS_DIR="${CMAKE_SOURCE_DIR}/../tmp/projects/native-tests")
if(WIN32)
    target_link_libraries(streamfind_project_runtime_store_recovery_contract PRIVATE ws2_32 shell32)
endif()
add_test(NAME streamfind_project_runtime_store_recovery_contract
    COMMAND streamfind_project_runtime_store_recovery_contract)
set_tests_properties(streamfind_project_runtime_store_recovery_contract PROPERTIES LABELS "framework")

set(STREAMFIND_RUNTIME_RETRY_WORKER_DIR "${CMAKE_CURRENT_BINARY_DIR}/runtime-retry-worker")
file(MAKE_DIRECTORY "${STREAMFIND_RUNTIME_RETRY_WORKER_DIR}")
configure_file(
    "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/service/worker-runtime-retry.json"
    "${STREAMFIND_RUNTIME_RETRY_WORKER_DIR}/streamfind.json"
    COPYONLY)
add_executable(streamfind_project_runtime_execution_retry_contract
    ../../service/tests/project_runtime_execution_retry_contract.cpp
    ../../service/src/project_runtime_manager.cpp
    ../../service/src/result_store.cpp
    ../../service/src/worker_supervisor.cpp
    ../../service/src/worker_handle_broker.cpp)
target_link_libraries(streamfind_project_runtime_execution_retry_contract PRIVATE
    streamfind::cpp_core streamfind::cpp_sdk)
target_include_directories(streamfind_project_runtime_execution_retry_contract PRIVATE
    ../../service/include)
target_compile_definitions(streamfind_project_runtime_execution_retry_contract PRIVATE
    STREAMFIND_TEST_PROJECTS_DIR="${CMAKE_SOURCE_DIR}/../tmp/projects/native-tests"
    STREAMFIND_RETRY_WORKER_DIR="${STREAMFIND_RUNTIME_RETRY_WORKER_DIR}")
add_dependencies(streamfind_project_runtime_execution_retry_contract streamfind_worker_fixture)
add_custom_command(TARGET streamfind_project_runtime_execution_retry_contract POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:streamfind_worker_fixture>"
        "${STREAMFIND_RUNTIME_RETRY_WORKER_DIR}/streamfind-worker${CMAKE_EXECUTABLE_SUFFIX}")
if(WIN32)
    target_link_libraries(streamfind_project_runtime_execution_retry_contract PRIVATE ws2_32 shell32)
endif()
add_test(NAME streamfind_project_runtime_execution_retry_contract
    COMMAND streamfind_project_runtime_execution_retry_contract)
set_tests_properties(streamfind_project_runtime_execution_retry_contract PROPERTIES
    LABELS "framework" TIMEOUT 30)

add_executable(streamfind_project_runtime_scheduler_coordinator_contract
    ../../service/tests/project_runtime_scheduler_coordinator_contract.cpp
    ../../service/src/project_runtime_manager.cpp
    ../../service/src/result_store.cpp
    ../../service/src/worker_supervisor.cpp
    ../../service/src/worker_handle_broker.cpp)
target_link_libraries(streamfind_project_runtime_scheduler_coordinator_contract PRIVATE
    streamfind::cpp_core streamfind::cpp_sdk)
target_include_directories(streamfind_project_runtime_scheduler_coordinator_contract PRIVATE
    ../../service/include)
target_compile_definitions(streamfind_project_runtime_scheduler_coordinator_contract PRIVATE
    STREAMFIND_TEST_PROJECTS_DIR="${CMAKE_SOURCE_DIR}/../tmp/projects/native-tests"
    STREAMFIND_RETRY_WORKER_DIR="${STREAMFIND_RUNTIME_RETRY_WORKER_DIR}")
add_dependencies(streamfind_project_runtime_scheduler_coordinator_contract streamfind_worker_fixture)
add_custom_command(TARGET streamfind_project_runtime_scheduler_coordinator_contract POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "$<TARGET_FILE:streamfind_worker_fixture>"
        "${STREAMFIND_RUNTIME_RETRY_WORKER_DIR}/streamfind-worker${CMAKE_EXECUTABLE_SUFFIX}")
if(WIN32)
    target_link_libraries(streamfind_project_runtime_scheduler_coordinator_contract PRIVATE ws2_32 shell32)
endif()
add_test(NAME streamfind_project_runtime_scheduler_coordinator_contract
    COMMAND streamfind_project_runtime_scheduler_coordinator_contract)
set_tests_properties(streamfind_project_runtime_scheduler_coordinator_contract PROPERTIES
    LABELS "framework" TIMEOUT 60)


add_executable(streamfind_workflow_result_table_contract unit/workflow_result_table_contract.cpp)
target_link_libraries(streamfind_workflow_result_table_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_workflow_result_table_contract COMMAND streamfind_workflow_result_table_contract)
set_tests_properties(streamfind_workflow_result_table_contract PROPERTIES
    LABELS "framework"
    ENVIRONMENT "STREAMFIND_CATALOGUE=${STREAMFIND_SEMANTIC_DIR}/catalogue.duckdb")

add_executable(streamfind_execution_lifecycle_contract unit/execution_lifecycle_contract.cpp)
target_link_libraries(streamfind_execution_lifecycle_contract PRIVATE streamfind::cpp_core)
target_compile_definitions(streamfind_execution_lifecycle_contract PRIVATE
    STREAMFIND_MULTIPROJECT_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/project/multiproject.json"
    STREAMFIND_EXECUTION_LIFECYCLE_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/execution/execution_lifecycle.json"
    STREAMFIND_MCP_EXECUTION_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/fixtures/mcp/execution_contract.json"
)
add_test(NAME streamfind_execution_lifecycle_contract COMMAND streamfind_execution_lifecycle_contract)
set_tests_properties(streamfind_execution_lifecycle_contract PROPERTIES LABELS "framework")

add_executable(streamfind_mcp_schema_contract unit/mcp_schema_contract.cpp)
target_link_libraries(streamfind_mcp_schema_contract PRIVATE streamfind::cpp_core)
add_dependencies(streamfind_mcp_schema_contract streamfind_aggregate_catalogue)
target_compile_definitions(streamfind_mcp_schema_contract PRIVATE
    STREAMFIND_CATALOGUE_PATH="${STREAMFIND_SEMANTIC_DIR}/catalogue.duckdb")
add_test(NAME streamfind_mcp_schema_contract COMMAND streamfind_mcp_schema_contract)
set_tests_properties(streamfind_mcp_schema_contract PROPERTIES
    LABELS "framework"
    ENVIRONMENT "STREAMFIND_CATALOGUE=${STREAMFIND_SEMANTIC_DIR}/catalogue.duckdb")

add_executable(streamfind_artifact_publication_contract unit/artifact_publication_contract.cpp)
target_link_libraries(streamfind_artifact_publication_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_artifact_publication_contract COMMAND streamfind_artifact_publication_contract)
set_tests_properties(streamfind_artifact_publication_contract PROPERTIES LABELS "framework")

add_executable(streamfind_mixed_plugin_workflow_artifact_contract unit/mixed_plugin_workflow_artifact_contract.cpp)
target_link_libraries(streamfind_mixed_plugin_workflow_artifact_contract PRIVATE streamfind::cpp_core)
add_test(NAME streamfind_mixed_plugin_workflow_artifact_contract COMMAND streamfind_mixed_plugin_workflow_artifact_contract)
set_tests_properties(streamfind_mixed_plugin_workflow_artifact_contract PROPERTIES LABELS "framework")

add_executable(streamfind_dependency_smoke unit/dependency_smoke.cpp)
target_link_libraries(streamfind_dependency_smoke PRIVATE streamfind::duckdb streamfind::openbabel)
target_include_directories(streamfind_dependency_smoke PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../vendor
    ${CMAKE_CURRENT_SOURCE_DIR}/../../vendor/openbabel/openbabel-3-2-0/include
)
if(MSVC)
    target_link_options(streamfind_dependency_smoke PRIVATE "/WHOLEARCHIVE:$<TARGET_FILE:streamfind_openbabel>")
elseif(UNIX OR MINGW)
    target_link_options(streamfind_dependency_smoke PRIVATE
        "-Wl,--whole-archive"
        "$<TARGET_FILE:streamfind_openbabel>"
        "-Wl,--no-whole-archive"
    )
endif()
add_test(NAME streamfind_dependency_smoke COMMAND streamfind_dependency_smoke)
set_tests_properties(streamfind_dependency_smoke PROPERTIES
    LABELS "framework"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../../vendor/openbabel/openbabel-3-2-0/data"
)

foreach(_test_target IN ITEMS
    streamfind_workflow_logic_contract
    streamfind_workflow_subgraph_contract
    streamfind_workflow_conditional_branch_contract
    streamfind_workflow_bounded_iteration_contract
    streamfind_project_lifecycle_contract
    streamfind_fingerprint_contract
    streamfind_plugin_loader_failure_contract
    streamfind_plugin_configuration_validation
    streamfind_dynamic_schema_contract
    streamfind_workflow_result_table_contract
    streamfind_execution_lifecycle_contract
    streamfind_mixed_plugin_workflow_artifact_contract
    streamfind_project_runtime_store_recovery_contract
)
    add_dependencies(${_test_target} streamfind_aggregate_catalogue)
    if(WIN32)
        add_custom_command(TARGET ${_test_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:streamfind::duckdb>"
                "$<TARGET_FILE_DIR:${_test_target}>"
        )
        if(MINGW)
            foreach(_mingw_runtime IN ITEMS
                libgcc_s_seh-1.dll
                libstdc++-6.dll
                libwinpthread-1.dll)
                add_custom_command(TARGET ${_test_target} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                        "${STREAMFIND_MINGW_RUNTIME_DIR}/${_mingw_runtime}"
                        "$<TARGET_FILE_DIR:${_test_target}>"
                )
            endforeach()
        endif()
    endif()
endforeach()
