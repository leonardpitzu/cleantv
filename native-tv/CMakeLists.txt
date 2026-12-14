cmake_minimum_required(VERSION 3.16)
project(nativetv_tv VERSION 0.1.0 LANGUAGES C CXX)
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" NATIVETV_SERVER_VERSION LIMIT_COUNT 1)
if(NOT NATIVETV_SERVER_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
  message(FATAL_ERROR "native-tv/VERSION must contain a semantic release version")
endif()
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# GCC 15's -Wdangling-pointer reads the temporary header list handed to HttpExchange::respond
# (tests/http_server.cpp, http_static_assets.cpp) as a pointer that outlives it; respond copies it, so
# the code is right. The warning stays on and no longer fails the -Werror targets.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 15)
  add_compile_options($<$<COMPILE_LANGUAGE:CXX>:-Wno-error=dangling-pointer>)
endif()
option(NATIVETV_SANITIZE "Enable host address and undefined-behavior sanitizers" OFF)

option(NATIVETV_STATIC_JSON "Embed json-c in TV executables" ${CMAKE_CROSSCOMPILING})
set(NATIVETV_SDK_SYSROOT "" CACHE PATH "webOS SDK sysroot used to stage runtime libraries")
find_package(PkgConfig REQUIRED)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)
pkg_check_modules(JSON REQUIRED IMPORTED_TARGET json-c)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
add_library(nativetv_core src/core/json.cpp src/core/sha256.cpp src/core/md5.cpp)
target_include_directories(nativetv_core PUBLIC src)
if(NATIVETV_STATIC_JSON)
  find_file(JSON_ARCHIVE libjson-c.a HINTS ${JSON_LIBRARY_DIRS})
  if(NOT JSON_ARCHIVE)
    message(FATAL_ERROR "The TV SDK must provide the json-c static archive")
  endif()
  target_include_directories(nativetv_core SYSTEM PUBLIC ${JSON_INCLUDE_DIRS})
  target_link_libraries(nativetv_core PUBLIC "${JSON_ARCHIVE}" ${CMAKE_DL_LIBS})
else()
  target_link_libraries(nativetv_core PUBLIC PkgConfig::JSON)
endif()
target_compile_options(nativetv_core PRIVATE -Wall -Wextra -Werror)
add_library(nativetv_say src/domain/say.cpp)
target_link_libraries(nativetv_say PUBLIC nativetv_core Threads::Threads)
target_compile_options(nativetv_say PRIVATE -Wall -Wextra -Werror)
add_library(nativetv_names src/domain/names.cpp)
target_link_libraries(nativetv_names PUBLIC nativetv_core nativetv_say)
target_compile_options(nativetv_names PRIVATE -Wall -Wextra -Werror)
add_library(nativetv_state src/domain/live_state.cpp)
target_link_libraries(nativetv_state PUBLIC nativetv_core nativetv_names)
target_compile_options(nativetv_state PRIVATE -Wall -Wextra -Werror)
add_library(nativetv_daemon
  src/daemon/child_process.cpp src/daemon/command_policy.cpp
  src/daemon/adblock_manager.cpp src/daemon/config.cpp src/daemon/devtools_firewall.cpp
  src/daemon/ha_discovery.cpp src/daemon/ha_discovery_templates.cpp
  src/daemon/ha_entity_catalogue.cpp
  src/daemon/stats_collector.cpp
  src/daemon/hostname_cache.cpp
  src/daemon/services_keeper.cpp
  src/daemon/update_blocker.cpp
  src/daemon/event_loop.cpp src/daemon/heartbeat.cpp src/daemon/json_file.cpp
  src/daemon/hdmi_seen.cpp src/daemon/last_app.cpp src/daemon/apps_state.cpp
  src/daemon/media_seen.cpp
  src/daemon/logger.cpp src/daemon/luna.cpp src/daemon/mqtt_setup.cpp
  src/daemon/mqtt_availability.cpp
  src/daemon/mqtt_client.cpp src/daemon/mqtt_command_router.cpp
  src/daemon/ntp_client.cpp src/daemon/paths.cpp
  src/daemon/mqtt_state_publisher.cpp src/daemon/mqtt_telemetry_publisher.cpp src/daemon/mqtt_publish_payload.cpp
  src/daemon/mqtt_topics.cpp
  src/daemon/remote_battery.cpp src/daemon/remote_buttons.cpp
  src/daemon/state_subscriptions.cpp
  src/daemon/syslog_forwarder.cpp)
target_link_libraries(nativetv_daemon PUBLIC nativetv_core nativetv_state
  Threads::Threads PkgConfig::CURL)
target_link_libraries(nativetv_daemon PUBLIC nativetv_history)
target_compile_options(nativetv_daemon PRIVATE -Wall -Wextra -Werror)
add_library(civetweb STATIC third_party/civetweb/src/civetweb.c)
target_include_directories(civetweb PUBLIC third_party/civetweb)
target_compile_definitions(civetweb PRIVATE USE_IPV6 NO_SSL NO_CGI NO_WEBSOCKET
  NO_ZLIB NO_LUA NO_DUKTAPE USE_STACK_SIZE=262144)
target_link_libraries(civetweb PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
add_library(nativetv_http_server src/daemon/http_auth.cpp src/daemon/http_csrf.cpp
  src/daemon/http_caps.cpp src/daemon/http_frontdoor.cpp
  src/daemon/http_proxy.cpp src/daemon/http_server.cpp src/daemon/http_static_assets.cpp
  src/daemon/state_node_bridge.cpp)
target_link_libraries(nativetv_http_server PUBLIC nativetv_daemon civetweb ZLIB::ZLIB)
target_link_libraries(nativetv_http_server PUBLIC nativetv_history)
target_compile_options(nativetv_http_server PRIVATE -Wall -Wextra -Werror)
add_library(nativetv_metrics src/service/kernel_files.cpp src/service/process_metrics.cpp
  src/service/system_metrics.cpp src/service/hdmi_inputs.cpp src/service/logs.cpp
  src/service/ntp.cpp src/service/cpu_windows.cpp src/service/network_rates.cpp
  src/service/syslog.cpp src/service/prometheus.cpp src/service/oled_care.cpp
  src/service/stuck_child_reaper.cpp
  src/service/sound_outputs.cpp)
target_link_libraries(nativetv_metrics PUBLIC nativetv_core nativetv_names Threads::Threads)
target_compile_options(nativetv_metrics PRIVATE -Wall -Wextra -Werror)
add_library(nativetv_history src/service/history.cpp src/service/history_recorder.cpp)
target_link_libraries(nativetv_history PUBLIC nativetv_core nativetv_names nativetv_state)
target_compile_options(nativetv_history PRIVATE -Wall -Wextra -Werror)
add_library(nativetv_tv_services src/service/control_commands.cpp src/service/js_values.cpp
  src/service/adblock.cpp src/service/adblock_store.cpp src/service/app_ids.cpp
  src/service/app_list.cpp src/service/app_icons.cpp src/service/app_kinds.cpp
  src/service/stats_fields.cpp src/service/lg_settings.cpp src/service/piccap.cpp
  src/service/privacy_consent.cpp src/service/privacy_service.cpp
  src/service/config_settings.cpp src/service/remote_input.cpp
  src/service/background_services.cpp)
target_link_libraries(nativetv_tv_services PUBLIC nativetv_core nativetv_names
  PkgConfig::CURL ZLIB::ZLIB)
target_compile_options(nativetv_tv_services PRIVATE -Wall -Wextra -Werror)
target_link_libraries(nativetv_daemon PUBLIC nativetv_metrics nativetv_tv_services)
target_link_libraries(nativetv_http_server PUBLIC nativetv_metrics nativetv_tv_services)
add_executable(cleantv-service src/service/main.cpp)
target_link_libraries(cleantv-service PRIVATE nativetv_metrics)
target_compile_options(cleantv-service PRIVATE -Wall -Wextra -Werror)
add_executable(cleantv-daemon src/daemon/main.cpp)
target_link_libraries(cleantv-daemon PRIVATE nativetv_http_server)
target_compile_definitions(cleantv-daemon PRIVATE
  NATIVETV_SERVER_VERSION="${NATIVETV_SERVER_VERSION}")
target_compile_options(cleantv-daemon PRIVATE -Wall -Wextra -Werror)
if(NOT APPLE)
  target_link_options(cleantv-service PRIVATE -static-libstdc++ -static-libgcc -Wl,--as-needed)
  target_link_options(cleantv-daemon PRIVATE -static-libstdc++ -static-libgcc -Wl,--as-needed)
endif()
if(CMAKE_CROSSCOMPILING)
  set_target_properties(cleantv-service cleantv-daemon PROPERTIES
    BUILD_RPATH "$ORIGIN"
    BUILD_WITH_INSTALL_RPATH TRUE
    INSTALL_RPATH "$ORIGIN")
endif()
if(NATIVETV_SANITIZE)
  target_compile_options(nativetv_core PUBLIC -fsanitize=address,undefined -fno-omit-frame-pointer)
  target_link_options(nativetv_core PUBLIC -fsanitize=address,undefined)
  target_compile_options(civetweb PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer)
endif()
include(CTest)
if(BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
  # Host daemon runtime tests use short SAM waits. Production SDK builds set
  # BUILD_TESTING=OFF and retain the full TV timings.
  target_compile_definitions(nativetv_daemon PRIVATE NATIVETV_TEST_FAST_SAM_TIMING=1)
endif()
if(BUILD_TESTING)
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  # CI has both and fails without them. Elsewhere the tests that run one skip
  # when it is missing (CTest lists them as skipped), so building and testing
  # need neither.
  find_program(OPENSSL_EXECUTABLE openssl)
  if(NOT OPENSSL_EXECUTABLE)
    if(DEFINED ENV{CI})
      message(FATAL_ERROR "OpenSSL is required for the custom-CA MQTT TLS test")
    endif()
    message(WARNING "openssl not found: native-mqtt-tls will be skipped")
    set(OPENSSL_EXECUTABLE "")
  endif()
  find_program(NODE_EXECUTABLE node)
  if(NOT NODE_EXECUTABLE)
    if(DEFINED ENV{CI})
      message(FATAL_ERROR "Node is required for the process CLI contract tests and the UI suites")
    endif()
    message(WARNING "node not found: native-process-contract, native-ui-suites and native-service-port will be skipped")
    # A command that exits 77, which those tests treat as a skip.
    set(NODE_EXECUTABLE "${Python3_EXECUTABLE}" -c "raise SystemExit(77)")
  endif()
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/daemon_runtime.py")
  add_executable(native-sha256-tests tests/sha256.cpp)
  target_link_libraries(native-sha256-tests PRIVATE nativetv_core)
  target_compile_options(native-sha256-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-sha256 COMMAND native-sha256-tests)
  add_test(NAME native-runtime COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/runtime_package.py")
  execute_process(
    COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tests/daemon_runtime.py" --list-tests
    RESULT_VARIABLE DAEMON_RUNTIME_LIST_RESULT
    OUTPUT_VARIABLE DAEMON_RUNTIME_LIST
    ERROR_VARIABLE DAEMON_RUNTIME_LIST_ERROR)
  if(NOT DAEMON_RUNTIME_LIST_RESULT EQUAL 0)
    message(FATAL_ERROR "Could not enumerate daemon runtime tests: ${DAEMON_RUNTIME_LIST_ERROR}")
  endif()
  string(STRIP "${DAEMON_RUNTIME_LIST}" DAEMON_RUNTIME_LIST)
  string(REPLACE "\n" ";" DAEMON_RUNTIME_CASES "${DAEMON_RUNTIME_LIST}")
  foreach(DAEMON_RUNTIME_CASE IN LISTS DAEMON_RUNTIME_CASES)
    if(NOT DAEMON_RUNTIME_CASE STREQUAL "")
      add_test(NAME "native-daemon-runtime-${DAEMON_RUNTIME_CASE}"
        COMMAND "${Python3_EXECUTABLE}"
          "${CMAKE_CURRENT_SOURCE_DIR}/tests/daemon_runtime.py"
          "$<TARGET_FILE:cleantv-daemon>"
          "DaemonRuntimeTests.${DAEMON_RUNTIME_CASE}")
    endif()
  endforeach()
  add_test(NAME native-adblock-frontdoor COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/adblock_frontdoor.py" "$<TARGET_FILE:cleantv-daemon>")
  add_test(NAME native-csrf-policy COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/check-csrf-policy.py")
  add_test(NAME native-caps-route-contract COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/check-native-caps.py")
  add_executable(native-http-server-tests tests/http_server.cpp)
  target_link_libraries(native-http-server-tests PRIVATE nativetv_http_server)
  target_compile_options(native-http-server-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-http-server COMMAND native-http-server-tests)
  add_executable(native-json-threads-tests tests/json_threads.cpp)
  target_link_libraries(native-json-threads-tests PRIVATE nativetv_daemon Threads::Threads)
  target_compile_options(native-json-threads-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-json-threads COMMAND native-json-threads-tests)
  add_executable(native-store-tests tests/json_file.cpp)
  target_link_libraries(native-store-tests PRIVATE nativetv_daemon)
  target_compile_options(native-store-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-store COMMAND native-store-tests)
  add_executable(native-hdmi-seen-tests tests/hdmi_seen.cpp)
  target_link_libraries(native-hdmi-seen-tests PRIVATE nativetv_daemon)
  target_compile_options(native-hdmi-seen-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-hdmi-seen COMMAND native-hdmi-seen-tests)
  add_executable(native-last-app-tests tests/last_app.cpp)
  target_link_libraries(native-last-app-tests PRIVATE nativetv_daemon)
  target_compile_options(native-last-app-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-last-app COMMAND native-last-app-tests)
  add_executable(native-apps-state-tests tests/apps_state.cpp)
  target_link_libraries(native-apps-state-tests PRIVATE nativetv_daemon)
  target_compile_options(native-apps-state-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-apps-state COMMAND native-apps-state-tests)
  add_executable(native-app-list-tests tests/app_list.cpp)
  target_link_libraries(native-app-list-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-app-list-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-app-list COMMAND native-app-list-tests)
  add_executable(native-daemon-tests tests/event_loop.cpp)
  target_link_libraries(native-daemon-tests PRIVATE nativetv_daemon)
  target_compile_options(native-daemon-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-daemon COMMAND native-daemon-tests)
  add_executable(native-config-tests tests/config.cpp)
  target_link_libraries(native-config-tests PRIVATE nativetv_daemon)
  target_compile_options(native-config-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-config COMMAND native-config-tests)
  add_executable(native-config-settings-tests tests/config_settings.cpp)
  target_link_libraries(native-config-settings-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-config-settings-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-config-settings COMMAND native-config-settings-tests)
  add_executable(native-ha-entity-catalogue-tests tests/ha_entity_catalogue.cpp)
  target_link_libraries(native-ha-entity-catalogue-tests PRIVATE nativetv_daemon)
  target_compile_options(native-ha-entity-catalogue-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-ha-entity-catalogue COMMAND native-ha-entity-catalogue-tests)
  add_executable(native-ha-discovery-tests tests/ha_discovery.cpp)
  target_link_libraries(native-ha-discovery-tests PRIVATE nativetv_daemon)
  target_compile_options(native-ha-discovery-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-ha-discovery COMMAND native-ha-discovery-tests)
  add_executable(native-sound-outputs-tests tests/sound_outputs.cpp)
  target_link_libraries(native-sound-outputs-tests PRIVATE nativetv_metrics)
  target_compile_options(native-sound-outputs-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-sound-outputs COMMAND native-sound-outputs-tests)
  add_test(NAME native-ha-golden
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/ha_golden.py
      $<TARGET_FILE:native-ha-entity-catalogue-tests> $<TARGET_FILE:native-ha-discovery-tests>)
  add_test(NAME native-ha-config-example
    COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/ha_config_example.py)
  set_tests_properties(native-ha-config-example PROPERTIES SKIP_RETURN_CODE 77)
  add_executable(native-app-icons-tests tests/app_icons.cpp)
  target_link_libraries(native-app-icons-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-app-icons-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-app-icons COMMAND native-app-icons-tests)
  add_executable(native-logger-tests tests/logger.cpp)
  target_link_libraries(native-logger-tests PRIVATE nativetv_daemon)
  target_compile_options(native-logger-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-logger COMMAND native-logger-tests)
  add_executable(native-child-tests tests/child_process.cpp)
  target_link_libraries(native-child-tests PRIVATE nativetv_daemon)
  target_compile_options(native-child-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-child COMMAND native-child-tests)
  add_executable(native-fake-luna-send tests/fake_luna_send.cpp)
  target_link_libraries(native-fake-luna-send PRIVATE nativetv_core Threads::Threads)
  target_compile_options(native-fake-luna-send PRIVATE -Wall -Wextra -Werror)
  add_executable(native-luna-tests tests/luna.cpp)
  target_link_libraries(native-luna-tests PRIVATE nativetv_daemon)
  target_compile_options(native-luna-tests PRIVATE -Wall -Wextra -Werror)
  target_compile_definitions(native-luna-tests PRIVATE
    NATIVETV_FAKE_LUNA_SEND="$<TARGET_FILE:native-fake-luna-send>")
  add_test(NAME native-luna COMMAND native-luna-tests)
  add_executable(native-command-policy-tests tests/command_policy.cpp)
  target_link_libraries(native-command-policy-tests PRIVATE nativetv_daemon)
  target_compile_options(native-command-policy-tests PRIVATE -Wall -Wextra -Werror)
  target_compile_definitions(native-command-policy-tests PRIVATE
    NATIVETV_FAKE_LUNA_SEND="$<TARGET_FILE:native-fake-luna-send>")
  add_dependencies(native-command-policy-tests native-fake-luna-send)
  add_test(NAME native-command-policy COMMAND native-command-policy-tests)
  add_executable(native-state-subscriptions-tests tests/state_subscriptions.cpp)
  target_link_libraries(native-state-subscriptions-tests PRIVATE nativetv_daemon)
  target_compile_options(native-state-subscriptions-tests PRIVATE -Wall -Wextra -Werror)
  target_compile_definitions(native-state-subscriptions-tests PRIVATE
    NATIVETV_FAKE_LUNA_SEND="$<TARGET_FILE:native-fake-luna-send>")
  add_dependencies(native-state-subscriptions-tests native-fake-luna-send)
  add_test(NAME native-state-subscriptions COMMAND native-state-subscriptions-tests)
  add_executable(native-remote-battery-tests tests/remote_battery.cpp)
  target_link_libraries(native-remote-battery-tests PRIVATE nativetv_daemon)
  target_compile_options(native-remote-battery-tests PRIVATE -Wall -Wextra -Werror)
  target_compile_definitions(native-remote-battery-tests PRIVATE
    NATIVETV_FAKE_LUNA_SEND="$<TARGET_FILE:native-fake-luna-send>")
  add_dependencies(native-remote-battery-tests native-fake-luna-send)
  add_test(NAME native-remote-battery COMMAND native-remote-battery-tests)
  add_executable(native-remote-input-tests tests/remote_input.cpp)
  target_link_libraries(native-remote-input-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-remote-input-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-remote-input COMMAND native-remote-input-tests)
  add_test(NAME native-system COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/system_metrics.py"
    "$<TARGET_FILE:cleantv-service>")
  add_executable(native-metrics-tests tests/process_metrics.cpp)
  target_link_libraries(native-metrics-tests PRIVATE nativetv_metrics)
  target_compile_options(native-metrics-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-metrics COMMAND native-metrics-tests)
  add_executable(native-prometheus-renderer src/service/prometheus_main.cpp)
  target_link_libraries(native-prometheus-renderer PRIVATE nativetv_metrics)
  target_compile_options(native-prometheus-renderer PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-prometheus-golden COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/prometheus_golden.py"
    "$<TARGET_FILE:native-prometheus-renderer>")
  add_executable(native-hdmi-inputs-tests tests/hdmi_inputs.cpp)
  target_link_libraries(native-hdmi-inputs-tests PRIVATE nativetv_metrics)
  target_compile_definitions(native-hdmi-inputs-tests PRIVATE NATIVETV_REPO_ROOT="${CMAKE_CURRENT_SOURCE_DIR}/..")
  target_compile_options(native-hdmi-inputs-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-hdmi-inputs COMMAND native-hdmi-inputs-tests)
  add_executable(native-logs-tests tests/logs.cpp)
  target_link_libraries(native-logs-tests PRIVATE nativetv_metrics)
  target_compile_options(native-logs-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-logs COMMAND native-logs-tests)
  add_executable(native-syslog-tests tests/syslog.cpp)
  target_link_libraries(native-syslog-tests PRIVATE nativetv_metrics)
  target_compile_options(native-syslog-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-syslog-format COMMAND native-syslog-tests)
  add_executable(native-syslog-forwarder-tests tests/syslog_forwarder.cpp)
  target_link_libraries(native-syslog-forwarder-tests PRIVATE nativetv_daemon)
  target_compile_options(native-syslog-forwarder-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-syslog-forwarder COMMAND native-syslog-forwarder-tests)
  add_executable(native-ntp-tests tests/ntp.cpp)
  target_link_libraries(native-ntp-tests PRIVATE nativetv_metrics)
  target_compile_options(native-ntp-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-ntp COMMAND native-ntp-tests)
  add_executable(native-ntp-client-tests tests/ntp_client.cpp)
  target_link_libraries(native-ntp-client-tests PRIVATE nativetv_daemon)
  target_compile_options(native-ntp-client-tests PRIVATE -Wall -Wextra -Werror)
  target_compile_definitions(native-ntp-client-tests PRIVATE
    NATIVETV_FAKE_LUNA_SEND="$<TARGET_FILE:native-fake-luna-send>")
  add_test(NAME native-ntp-client COMMAND native-ntp-client-tests)
  add_executable(native-cpu-windows-tests tests/cpu_windows.cpp)
  target_link_libraries(native-cpu-windows-tests PRIVATE nativetv_metrics)
  target_compile_options(native-cpu-windows-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-cpu-windows COMMAND native-cpu-windows-tests)
  add_executable(native-network-rates-tests tests/network_rates.cpp)
  target_link_libraries(native-network-rates-tests PRIVATE nativetv_metrics)
  target_compile_options(native-network-rates-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-network-rates COMMAND native-network-rates-tests)
  add_executable(native-history-tests tests/history.cpp)
  target_link_libraries(native-history-tests PRIVATE nativetv_history)
  target_compile_options(native-history-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-history COMMAND native-history-tests)
  add_executable(native-control-command-tests tests/control_commands.cpp)
  target_link_libraries(native-control-command-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-control-command-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-control-command COMMAND native-control-command-tests)
  add_executable(native-piccap-tests tests/piccap.cpp)
  target_link_libraries(native-piccap-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-piccap-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-piccap COMMAND native-piccap-tests)
  add_executable(native-oled-care-tests tests/oled_care.cpp)
  target_link_libraries(native-oled-care-tests PRIVATE nativetv_metrics)
  target_compile_options(native-oled-care-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-oled-care COMMAND native-oled-care-tests)
  add_executable(native-privacy-consent-tests tests/privacy_consent.cpp)
  target_link_libraries(native-privacy-consent-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-privacy-consent-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-privacy-consent COMMAND native-privacy-consent-tests)
  add_executable(native-privacy-service-tests tests/privacy_service.cpp)
  target_link_libraries(native-privacy-service-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-privacy-service-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-privacy-service COMMAND native-privacy-service-tests)
  add_executable(native-background-services-tests tests/background_services.cpp)
  target_link_libraries(native-background-services-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-background-services-tests PRIVATE
    -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-background-services COMMAND native-background-services-tests)
  add_executable(native-adblock-tests tests/adblock.cpp)
  target_link_libraries(native-adblock-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-adblock-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-adblock COMMAND native-adblock-tests)
  # Every manifest route answers with no Node behind the daemon and every switch on.
  add_test(NAME native-probe-node-free
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tests/contract/node-free-probe.py"
            $<TARGET_FILE:cleantv-daemon> --flags=all --timeout=3 --fail-on-node)
  set_tests_properties(native-probe-node-free PROPERTIES TIMEOUT 300 RUN_SERIAL TRUE)
  add_executable(native-adblock-manager-tests tests/adblock_manager.cpp)
  target_link_libraries(native-adblock-manager-tests PRIVATE nativetv_daemon)
  target_compile_options(native-adblock-manager-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-adblock-manager COMMAND native-adblock-manager-tests)
  add_executable(native-lg-settings-tests tests/lg_settings.cpp)
  target_link_libraries(native-lg-settings-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-lg-settings-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-lg-settings COMMAND native-lg-settings-tests)
  add_executable(native-devtools-firewall-tests tests/devtools_firewall.cpp)
  target_link_libraries(native-devtools-firewall-tests PRIVATE nativetv_daemon)
  target_compile_options(native-devtools-firewall-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-devtools-firewall COMMAND native-devtools-firewall-tests)
  add_executable(native-hostname-cache-tests tests/hostname_cache.cpp)
  target_link_libraries(native-hostname-cache-tests PRIVATE nativetv_daemon)
  target_compile_options(native-hostname-cache-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-hostname-cache COMMAND native-hostname-cache-tests)
  add_executable(native-static-assets-tests tests/http_static_assets.cpp)
  target_link_libraries(native-static-assets-tests PRIVATE nativetv_http_server)
  target_compile_options(native-static-assets-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-static-assets COMMAND native-static-assets-tests)
  # cleantvctl against a stand-in daemon; needs Linux's /proc and start-stop-daemon (skips, 77, elsewhere).
  add_test(NAME native-cleantvctl COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/cleantvctl_test.sh
           ${CMAKE_CURRENT_SOURCE_DIR}/lifecycle/cleantvctl)
  set_tests_properties(native-cleantvctl PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 240 RUN_SERIAL TRUE)
  # cleantvctl's systemd scope, against stand-in systemd-run and start-stop-daemon; runs anywhere.
  add_test(NAME native-cleantvctl-scope COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tests/cleantvctl_scope_test.sh
           ${CMAKE_CURRENT_SOURCE_DIR}/lifecycle/cleantvctl)
  set_tests_properties(native-cleantvctl-scope PROPERTIES TIMEOUT 60)
  add_executable(native-services-keeper-tests tests/services_keeper.cpp)
  target_link_libraries(native-services-keeper-tests PRIVATE nativetv_daemon)
  target_compile_options(native-services-keeper-tests PRIVATE -Wall -Wextra -Werror)
  target_compile_definitions(native-services-keeper-tests PRIVATE NATIVETV_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
  add_test(NAME native-services-keeper COMMAND native-services-keeper-tests)
  add_executable(native-update-blocker-tests tests/update_blocker.cpp)
  target_link_libraries(native-update-blocker-tests PRIVATE nativetv_daemon)
  target_compile_options(native-update-blocker-tests PRIVATE -Wall -Wextra -Werror)
  target_compile_definitions(native-update-blocker-tests PRIVATE
    NATIVETV_FAKE_LUNA_SEND="$<TARGET_FILE:native-fake-luna-send>")
  add_dependencies(native-update-blocker-tests native-fake-luna-send)
  add_test(NAME native-update-blocker COMMAND native-update-blocker-tests)
  add_executable(native-stats-fields-tests tests/stats_fields.cpp)
  target_link_libraries(native-stats-fields-tests PRIVATE nativetv_tv_services)
  target_compile_options(native-stats-fields-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-stats-fields
    COMMAND native-stats-fields-tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/stats-fields.json)
  add_executable(native-stats-collector-tests tests/stats_collector.cpp)
  target_link_libraries(native-stats-collector-tests PRIVATE nativetv_daemon)
  target_compile_options(native-stats-collector-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-stats-collector COMMAND native-stats-collector-tests)
  add_executable(native-mqtt-publish-tests tests/mqtt_publish_payload.cpp)
  target_link_libraries(native-mqtt-publish-tests PRIVATE nativetv_daemon)
  target_compile_options(native-mqtt-publish-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-mqtt-publish
    COMMAND native-mqtt-publish-tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/mqtt-publish.json)
  add_executable(native-mqtt-tls-probe tests/mqtt_tls_probe.cpp)
  target_link_libraries(native-mqtt-tls-probe PRIVATE nativetv_daemon)
  target_compile_options(native-mqtt-tls-probe PRIVATE -Wall -Wextra -Werror)
  add_executable(native-mqtt-client-tests tests/mqtt_client.cpp)
  target_link_libraries(native-mqtt-client-tests PRIVATE nativetv_daemon)
  target_compile_options(native-mqtt-client-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-mqtt-client COMMAND native-mqtt-client-tests)
  add_executable(native-mqtt-state-tests tests/mqtt_state.cpp)
  target_link_libraries(native-mqtt-state-tests PRIVATE nativetv_daemon)
  target_compile_options(native-mqtt-state-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-mqtt-state COMMAND native-mqtt-state-tests)
  add_executable(native-mqtt-telemetry-tests tests/mqtt_telemetry.cpp)
  target_link_libraries(native-mqtt-telemetry-tests PRIVATE nativetv_daemon)
  target_compile_options(native-mqtt-telemetry-tests PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-mqtt-telemetry COMMAND native-mqtt-telemetry-tests)
  add_executable(native-mqtt-command-router-tests tests/mqtt_command_router.cpp)
  target_link_libraries(native-mqtt-command-router-tests PRIVATE nativetv_daemon)
  target_compile_options(native-mqtt-command-router-tests PRIVATE
    -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-mqtt-command-router COMMAND native-mqtt-command-router-tests)
  add_executable(native-mqtt-availability-tests tests/mqtt_availability.cpp)
  target_link_libraries(native-mqtt-availability-tests PRIVATE nativetv_daemon)
  target_compile_options(native-mqtt-availability-tests PRIVATE
    -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-mqtt-availability COMMAND native-mqtt-availability-tests)
  add_executable(native-remote-buttons-tests tests/remote_buttons.cpp)
  target_link_libraries(native-remote-buttons-tests PRIVATE nativetv_daemon)
  target_compile_options(native-remote-buttons-tests PRIVATE
    -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME native-remote-buttons COMMAND native-remote-buttons-tests)
  add_test(NAME native-mqtt-tls COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/mqtt_tls_fixture.py"
    "$<TARGET_FILE:native-mqtt-tls-probe>" "${OPENSSL_EXECUTABLE}")
  add_test(NAME native-process-contract COMMAND ${NODE_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/process-contract.js" "$<TARGET_FILE:cleantv-service>")
  # The dashboard's scripts and the boot hook, run on the host.
  add_test(NAME native-ui-suites COMMAND ${NODE_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/ui/run.js")
  add_test(NAME native-service-port COMMAND ${NODE_EXECUTABLE}
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/service-port.js" "$<TARGET_FILE:cleantv-service>")
  set_tests_properties(native-mqtt-tls native-process-contract native-ui-suites native-service-port
    PROPERTIES SKIP_RETURN_CODE 77)
  add_test(NAME native-service-stuck-child-reaper COMMAND "${Python3_EXECUTABLE}"
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/stuck_child_reaper_runtime.py"
    "$<TARGET_FILE:cleantv-service>")
  add_executable(native-names-tests tests/names.cpp)
  target_link_libraries(native-names-tests PRIVATE nativetv_names)
  target_compile_options(native-names-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-names COMMAND native-names-tests)
  add_executable(native-tv-name-tests tests/tv_name.cpp)
  target_link_libraries(native-tv-name-tests PRIVATE nativetv_names)
  target_compile_definitions(native-tv-name-tests PRIVATE NATIVETV_TV_FIXTURES="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/tv")
  target_compile_options(native-tv-name-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-tv-name COMMAND native-tv-name-tests)
  add_executable(native-say-tests tests/say.cpp)
  target_link_libraries(native-say-tests PRIVATE nativetv_say)
  target_compile_options(native-say-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-say COMMAND native-say-tests)
  add_executable(native-live-state-tests tests/live_state.cpp)
  target_link_libraries(native-live-state-tests PRIVATE nativetv_state)
  target_compile_options(native-live-state-tests PRIVATE -Wall -Wextra -Werror)
  add_test(NAME native-live-state COMMAND native-live-state-tests)
  # These check with assert(), which a Release build (-DNDEBUG) compiles away.
  foreach(assert_test native-app-install-preview-tests native-app-catalog-frontdoor-tests
          native-app-package-inspector-tests native-app-package-policy-tests
          native-background-services-tests native-config-settings-tests
          native-mqtt-availability-tests native-remote-buttons-tests native-saved-pages-tests)
    if(TARGET ${assert_test})
      target_compile_options(${assert_test} PRIVATE -UNDEBUG)
    endif()
  endforeach()
endif()
install(TARGETS cleantv-service cleantv-daemon RUNTIME DESTINATION .)
