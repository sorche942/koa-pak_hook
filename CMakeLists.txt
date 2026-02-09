cmake_minimum_required(VERSION 3.20)

project(koa_pak_hook LANGUAGES CXX)

add_library(dinput8 SHARED
  src/dinput8_proxy.cpp
  dinput8.def
)

target_compile_features(dinput8 PRIVATE cxx_std_17)
target_compile_definitions(dinput8 PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)

set_target_properties(dinput8 PROPERTIES
  OUTPUT_NAME "dinput8"
  PREFIX ""
)

if(MINGW)
  # Prefer static runtime for easier drop-in deployment.
  target_link_options(dinput8 PRIVATE
    -static
    -static-libgcc
    -static-libstdc++
  )
endif()
