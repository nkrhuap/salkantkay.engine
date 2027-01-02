cmake_minimum_required(VERSION 3.14)
project(nkrhuap)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(NKRHUAP_STATIC_LTO "Build nkrhuap as static library with ThinLTO" OFF)

find_package(Vulkan REQUIRED COMPONENTS volk)
find_package(glm REQUIRED)

# INICIO - COMPILAR HLSL PARA SPIR-V
find_program(DXC_EXECUTABLE dxc HINTS "$ENV{VULKAN_SDK}/bin")

if(NOT DXC_EXECUTABLE)
  message(FATAL_ERROR "Compilador DXC não encontrado. Dá uma olhada no SDK do Vulkan.")
endif()

set(SHADERS
  src/shaders/shader.vert.hlsl
  src/shaders/shader.frag.hlsl
  src/shaders/shader_fade.frag.hlsl
  src/shaders/cull.comp.hlsl
  src/shaders/composite.vert.hlsl
  src/shaders/composite.frag.hlsl
)

set(SHADER_HEADERS
  ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/common.hlsli
  ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders/common_abi.hlsli
)

set(SHADER_OUTPUT_DIR "${CMAKE_BINARY_DIR}/src/shaders")
file(MAKE_DIRECTORY ${SHADER_OUTPUT_DIR})

set(SPV_OUTPUTS "")

foreach(SHADER IN LISTS SHADERS)
  get_filename_component(FILE_NAME ${SHADER} NAME_WLE)

  get_filename_component(EXT ${SHADER} EXT)

  set(SPV_FILE "${SHADER_OUTPUT_DIR}/${FILE_NAME}.spv")

  if(${FILE_NAME} MATCHES ".vert$")
    set(PROFILE "vs_6_2")
  elseif(${FILE_NAME} MATCHES ".frag$")
    set(PROFILE "ps_6_2")
  elseif(${FILE_NAME} MATCHES ".comp$")
    set(PROFILE "cs_6_2")
  endif()

  add_custom_command(
    OUTPUT ${SPV_FILE}
    COMMAND ${DXC_EXECUTABLE} -spirv -fspv-target-env=vulkan1.3 -I ${CMAKE_CURRENT_SOURCE_DIR}/src/shaders -T ${PROFILE} -E main ${CMAKE_CURRENT_SOURCE_DIR}/${SHADER} -Fo ${SPV_FILE}
    DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/${SHADER} ${SHADER_HEADERS}
    COMMENT "Compilando ${FILE_NAME}"
  )

  list(APPEND SPV_OUTPUTS ${SPV_FILE})
endforeach()

add_custom_target(CompileShaders ALL DEPENDS ${SPV_OUTPUTS})
# FIM - COMPILAR HLSL PARA SPIR-V

set(NKRHUAP_SOURCES
  "src/application.hpp"
  "src/application.cpp"
  "src/gpu_memory.hpp"
  "src/gpu_memory.cpp"
  "src/gpu_resources.hpp"
  "src/gpu_resources.cpp"
  "src/utils.hpp"
  "src/utils.cpp"
  "src/api_bridge.cpp"
)

if(NKRHUAP_STATIC_LTO)
  add_library(nkrhuap STATIC ${NKRHUAP_SOURCES})
  target_compile_definitions(nkrhuap PUBLIC NKRHUAP_STATIC)
  if(MSVC)
    target_compile_options(nkrhuap PRIVATE /clang:-flto=thin)
  else()
    target_compile_options(nkrhuap PRIVATE -flto=thin)
  endif()
else()
  add_library(nkrhuap SHARED ${NKRHUAP_SOURCES})
  target_compile_definitions(nkrhuap PRIVATE BUILD_DLL)
endif()

target_include_directories(nkrhuap PUBLIC
  include
)

target_compile_features(nkrhuap PRIVATE cxx_std_23)

add_dependencies(nkrhuap CompileShaders)

if(WIN32)
  target_compile_definitions(nkrhuap PRIVATE
    VK_USE_PLATFORM_WIN32_KHR
    WIN32_LEAN_AND_MEAN
    NOMINMAX
  )
endif()

target_link_libraries(nkrhuap PRIVATE
  Vulkan::Headers
  Vulkan::volk
  glm::glm
)
