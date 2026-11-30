# ============================================================================
#  sensors/ — Skyggelund Saga / Fastgrundr sensor-lag (accelerometer).
#  Statisk bibliotek uden eksterne afhængigheder (libdbus dlopen'es ved
#  køretid), så både Skyggelund-Saga og sensor-check kan linke det.
# ============================================================================
add_library(skyggelund_sensors STATIC
  src/analytics.cpp
  src/guard.cpp
  src/sources.cpp
  src/sensord_source.cpp
  src/iio_source.cpp
  src/selftest.cpp
)
target_include_directories(skyggelund_sensors PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(skyggelund_sensors PUBLIC ${CMAKE_DL_LIBS})

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(skyggelund_sensors PRIVATE -Wall -Wextra -Wpedantic)
endif()
