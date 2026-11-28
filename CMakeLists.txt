cmake_minimum_required(VERSION 3.16)
project(PRS_ShallowWater_Erosion VERSION 2.0 LANGUAGES CXX)

# PRS – Shallow-water and Terrain Erosion
#
# Faza 2 (aktuelna): prs_erosion – SERIJSKI konzolni simulator hidrauličke erozije metodom virtuelnih cijevi.
#   Ulaz: PNG/JPEG height mapa + kiša (L/m², h). Izlaz: erodirana 16-bitna PNG height mapa + izvještaj.
#   Namjerno BEZ OpenMP-a, bez SIMD intrinsics/AVX2 zastavica, bez dretvi i GPU-a (zahtjev AC7).
#   (Faza 1 – SIMD/OpenMP benchmark – uklonjena je iz radnog stabla; ostaje u git historiji, commit 78e7b52.)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(PRS_BUILD_TESTS "Testovi (prs_erosion_tests)" ON)

# ---------------------------------------------------------------- faza 2: biblioteka simulatora
# Numerika (VirtualPipesSolver, HydraulicErosion, ErosionSimulation) ne zavisi od konzole ni od biblioteke
# za slike; HeightmapIO/ImageWriter/ResultExport su odvojeni slojevi za ulaz i izlaz.
add_library(prs_erosion_core STATIC
  src/Heightmap.cpp
  src/Rainfall.cpp
  src/SimulationConfig.cpp
  src/VirtualPipesSolver.cpp
  src/HydraulicErosion.cpp
  src/ErosionSimulation.cpp
  src/HeightmapIO.cpp
  src/ImageWriter.cpp
  src/ResultExport.cpp
  src/ConsoleInput.cpp
  src/TerrainMetadata.cpp
  src/LocalTerrainServer.cpp
)
target_include_directories(prs_erosion_core PUBLIC include)
if(WIN32)
  target_link_libraries(prs_erosion_core PUBLIC ws2_32) # Winsock: lokalni server za birač terena (127.0.0.1)
endif()
if(MSVC)
  # /utf-8: izvorni fajlovi su UTF-8 (dijakritici u komentarima); /permissive-: standardni C++
  target_compile_options(prs_erosion_core PUBLIC /W4 /EHsc /utf-8 /permissive-)
else()
  target_compile_options(prs_erosion_core PUBLIC -Wall -Wextra -Wpedantic)
endif()

add_executable(prs_erosion src/main.cpp)
target_link_libraries(prs_erosion PRIVATE prs_erosion_core)
if(WIN32)
  target_link_libraries(prs_erosion PRIVATE shell32) # CommandLineToArgvW (UTF-8 argumenti)
endif()

# ---------------------------------------------------------------- prikaz rezultata kroz renderer
# Erodirani teren se na kraju prikazuje u OpenGL forward rendereru (github.com/bazman11/opengl-forward-renderer-erosion).
# Renderer se preuzima automatski (FetchContent; prvi build traje duže jer se grade GLFW, Assimp, ImGui...), ili se
# koristi lokalni klon: -DPRS_RENDERER_SOURCE_DIR=C:/put/do/opengl-forward-renderer-erosion.
# Sa -DPRS_WITH_RENDERER=OFF program se gradi bez OpenGL-a (rezultat ostaje samo u fajlovima u output/).
option(PRS_WITH_RENDERER "Prikaz erodiranog terena kroz OpenGL renderer" ON)
set(PRS_RENDERER_SOURCE_DIR "" CACHE PATH "Lokalni klon renderera (prazno = preuzmi sa GitHuba)")
set(PRS_RENDERER_GIT_REPOSITORY "https://github.com/bazman11/opengl-forward-renderer-erosion.git" CACHE STRING "Git repozitorij renderera")
set(PRS_RENDERER_GIT_TAG "claude/project-thread-hx23vq" CACHE STRING "Grana, tag ili commit renderera")

if(PRS_WITH_RENDERER)
  if(CMAKE_VERSION VERSION_LESS 3.26)
    message(FATAL_ERROR "Renderer traži CMake >= 3.26 (ili konfigurišite sa -DPRS_WITH_RENDERER=OFF).")
  endif()
  set(FORWARD_RENDERER_BUILD_TEST_APP OFF CACHE BOOL "" FORCE) # samo biblioteka RendererLib, bez demo scena
  if(PRS_RENDERER_SOURCE_DIR)
    add_subdirectory("${PRS_RENDERER_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/forward_renderer")
  else()
    include(FetchContent)
    FetchContent_Declare(forward_renderer
      GIT_REPOSITORY ${PRS_RENDERER_GIT_REPOSITORY}
      GIT_TAG        ${PRS_RENDERER_GIT_TAG}
      GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(forward_renderer)
  endif()

  # Sloj prikaza: jedini dio programa koji zna za renderer. Ne povezuje se s prs_erosion_core, pa stroge zastavice
  # simulatora (/W4 /permissive-, -Wpedantic) ne važe za zaglavlja renderera.
  add_library(prs_viewer STATIC src/viewer/ErosionViewer.cpp)
  target_include_directories(prs_viewer PUBLIC include)
  target_link_libraries(prs_viewer PRIVATE RendererLib)
  if(MSVC)
    target_compile_options(prs_viewer PRIVATE /utf-8 /EHsc)
  endif()

  # Renderer učitava shadere iz "assets/shaders/..." relativno na tekući folder: kopiraju se u <folder programa>/renderer,
  # zajedno s postavkama prozora. Program za vrijeme prikaza privremeno radi iz tog foldera.
  set(_prs_renderer_runtime "$<TARGET_FILE_DIR:prs_erosion>/renderer")
  add_custom_command(TARGET prs_erosion POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_prs_renderer_runtime}/assets/shaders" "${_prs_renderer_runtime}/config"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "$<TARGET_PROPERTY:RendererLib,RENDERER_ROOT_DIR>/assets/shaders"
            "${_prs_renderer_runtime}/assets/shaders"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/src/viewer/settings.json"
            "${_prs_renderer_runtime}/config/settings.json"
    COMMENT "Kopiram shadere renderera u ${_prs_renderer_runtime}"
  )
else()
  add_library(prs_viewer STATIC src/viewer/ErosionViewerStub.cpp)
  target_include_directories(prs_viewer PUBLIC include)
endif()
target_link_libraries(prs_erosion PRIVATE prs_viewer)

if(PRS_BUILD_TESTS)
  enable_testing()
  add_executable(prs_erosion_tests
    tests/test_main.cpp
    tests/HeightmapTests.cpp
    tests/RainfallTests.cpp
    tests/WaterConservationTests.cpp
    tests/ErosionTests.cpp
    tests/ScenarioTests.cpp
    tests/TerrainMetadataTests.cpp
    tests/TerrainReceiverTests.cpp
  )
  target_link_libraries(prs_erosion_tests PRIVATE prs_erosion_core)
  # Radni folder = korijen projekta, da testovi nađu assets/heightmaps (primjeri height mapa).
  add_test(NAME erosion_tests COMMAND prs_erosion_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endif()

