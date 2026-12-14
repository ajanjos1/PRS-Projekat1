cmake_minimum_required(VERSION 3.16)
project(PRS_ShallowWater_Erosion VERSION 2.0 LANGUAGES CXX)

# PRS – Shallow-water and Terrain Erosion
#
# Faza 2: prs_erosion – konzolni simulator hidrauličke erozije metodom virtuelnih cijevi.
#   Ulaz: PNG/JPEG height mapa + kiša (L/m², h). Izlaz: erodirana 16-bitna PNG height mapa + izvještaj.
#   (Faza 1 – SIMD/OpenMP benchmark – uklonjena je iz radnog stabla; ostaje u git historiji, commit 78e7b52.)
#
# GRANA `paralelizacija`: dodana je optimizacija i paralelizacija na procesoru (OpenMP + `#pragma omp simd`).
#   Faza 2 je po zahtjevu AC7 bila namjerno serijska; sa -DPRS_ENABLE_OPENMP=OFF pragme se ignorišu, pa je
#   program ponovo čisto serijski (ali s optimizovanom aritmetikom, vidi ispod).
#   Teren je bit po bit identičan bez obzira na broj niti. U odnosu na fazu 2 postoji mala razlika u
#   zaokruživanju, jer formula trenja sada ima jedno dijeljenje umjesto dva; bilansi su nepromijenjeni.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(PRS_BUILD_TESTS "Testovi (prs_erosion_tests)" ON)
# OFF vraća ponašanje faze 2 (čisto serijski program, bez ijedne niti).
option(PRS_ENABLE_OPENMP "Paralelizacija petlji po ćelijama (OpenMP)" ON)

# Runtime biblioteke se vezuju DINAMICKI (na Windowsu /MD, ne /MT). To je i CMake-ov podrazumijevani izbor,
# ali se ovdje pise izricito: profileri paralelnih regija traze dinamicki vezan OpenMP runtime, jer staticka
# verzija ne nosi oznake preko kojih profiler te regije prepoznaje.
if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")
endif()

# ---------------------------------------------------------------- faza 2: biblioteka simulatora
# Numerika (VirtualPipesSolver, HydraulicErosion, ErosionSimulation) ne zavisi od konzole ni od biblioteke
# za slike; HeightmapIO/ImageWriter/ResultExport su odvojeni slojevi za ulaz i izlaz.
add_library(prs_erosion_core STATIC
  src/Heightmap.cpp
  src/Rainfall.cpp
  src/SimulationConfig.cpp
  src/VirtualPipesSolver.cpp
  src/VirtualPipesAvx2.cpp
  src/HydraulicErosion.cpp
  src/ErosionSimulation.cpp
  src/LocalTimeStepper.cpp
  src/HeightmapIO.cpp
  src/ImageWriter.cpp
  src/ResultExport.cpp
  src/ConsoleInput.cpp
  src/TerrainMetadata.cpp
  src/LocalTerrainServer.cpp
)
target_include_directories(prs_erosion_core PUBLIC include)

# ---------------------------------------------------------------- SIMD: ručna AVX2 verzija petlji virtuelnih cijevi
# Samo VirtualPipesAvx2.cpp se prevodi sa AVX2 (ostatak programa radi i na procesoru bez AVX2); program pri
# pokretanju provjeri procesor (cpuid) i AVX2 petlje koristi samo ako ih procesor ima. -ffp-contract=off: bez FMA
# spajanja a·b + c, da rezultat ostane bit-identičan skalarnom kodu. -DPRS_ENABLE_AVX2=OFF isključuje AVX2 verziju.
option(PRS_ENABLE_AVX2 "Ručna AVX2 verzija petlji virtuelnih cijevi (x86-64)" ON)
if(PRS_ENABLE_AVX2 AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(AMD64|amd64|x86_64|x64|i[3-6]86)$")
  target_compile_definitions(prs_erosion_core PRIVATE PRS_HAS_AVX2_KERNELS=1)
  if(MSVC)
    set_source_files_properties(src/VirtualPipesAvx2.cpp PROPERTIES COMPILE_OPTIONS "/arch:AVX2")
  else()
    set_source_files_properties(src/VirtualPipesAvx2.cpp PROPERTIES COMPILE_OPTIONS "-mavx2;-ffp-contract=off")
  endif()
  message(STATUS "AVX2 petlje virtuelnih cijevi: UKLJUCENE (koriste se ako procesor ima AVX2)")
endif()
if(WIN32)
  target_link_libraries(prs_erosion_core PUBLIC ws2_32) # Winsock: lokalni server za birač terena (127.0.0.1)
endif()
# std::thread: pozadinska dretva lokalnog servera (napredak simulacije u pregledniku)
find_package(Threads REQUIRED)
target_link_libraries(prs_erosion_core PUBLIC Threads::Threads)
if(MSVC)
  # /utf-8: izvorni fajlovi su UTF-8 (dijakritici u komentarima); /permissive-: standardni C++
  target_compile_options(prs_erosion_core PUBLIC /W4 /EHsc /utf-8 /permissive-)
else()
  target_compile_options(prs_erosion_core PUBLIC -Wall -Wextra -Wpedantic)
endif()

# ---------------------------------------------------------------- OpenMP (paralelizacija po redovima mreže)
# Faze jednog koraka su petlje u kojima ćelija piše samo svoje vrijednosti, pa se dijele po redovima.
# Bez OpenMP-a se program i dalje prevodi i radi serijski (pragme se tada ignorišu).
# macOS: libomp dolazi iz Homebrewa, pa se putanja prosljeđuje preko OpenMP_ROOT.
set(PRS_OPENMP_AKTIVAN FALSE)
if(PRS_ENABLE_OPENMP)
  if(MSVC)
    # Visual Studio: klasični /openmp je OpenMP 2.0 i NE podržava reduction(max:...).
    # /openmp:llvm to podržava, ali `omp simd` traži /openmp:experimental, pa se taj savjet na MSVC-u izostavlja
    # (makro PRS_OMP_SIMD u VirtualPipesSolver.cpp).
    # /openmp:llvm dinamički veže libomp140.x86_64.dll. Bez te biblioteke program ne bi mogao ni da se pokrene, pa se
    # OpenMP uključuje samo ako se DLL nađe (u Visual Studio instalaciji ili u System32); inače program radi serijski.
    find_file(PRS_LIBOMP_DLL
      NAMES libomp140.x86_64.dll libomp140.x86.dll libomp140d.x86_64.dll
      HINTS "$ENV{VCToolsRedistDir}" "$ENV{VCToolsInstallDir}" "$ENV{VCINSTALLDIR}" "$ENV{SystemRoot}/System32"
      PATH_SUFFIXES x64/Microsoft.VC143.OpenMP.LLVM x86/Microsoft.VC143.OpenMP.LLVM
                    x64/Microsoft.VC142.OpenMP.LLVM bin/Hostx64/x64 bin/Hostx86/x86
      NO_DEFAULT_PATH)
    if(NOT PRS_LIBOMP_DLL)
      # Varijable VCToolsRedistDir i sl. postoje samo u "Developer" terminalu, a Pokreni.cmd radi iz običnog.
      # Zato se putanja izvede iz kompajlera: <VS>/VC/Tools/MSVC/<ver>/bin/Hostx64/x64/cl.exe -> <VS>/VC/Redist/MSVC/*/
      get_filename_component(_cl_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
      get_filename_component(_vc_root "${_cl_dir}/../../../../../.." ABSOLUTE)
      file(GLOB _libomp_kandidati
           "${_vc_root}/Redist/MSVC/*/x64/Microsoft.VC*.OpenMP.LLVM/libomp140.x86_64.dll")
      list(SORT _libomp_kandidati)
      if(_libomp_kandidati)
        list(GET _libomp_kandidati -1 _libomp_nadjen)
        set(PRS_LIBOMP_DLL "${_libomp_nadjen}" CACHE FILEPATH "libomp140 (OpenMP runtime za /openmp:llvm)" FORCE)
      endif()
    endif()
    if(PRS_LIBOMP_DLL)
      target_compile_options(prs_erosion_core PUBLIC /openmp:llvm)
      set(PRS_OPENMP_AKTIVAN TRUE)
      message(STATUS "OpenMP: UKLJUCEN (/openmp:llvm, ${PRS_LIBOMP_DLL})")
    else()
      message(WARNING "OpenMP: libomp140.x86_64.dll nije nadjen u Visual Studio instalaciji ni u System32, pa program "
                      "radi serijski. Za paralelno izvrsavanje podesi -DPRS_LIBOMP_DLL=<puna putanja do libomp140.x86_64.dll>.")
    endif()
  else()
    if(APPLE AND NOT DEFINED OpenMP_ROOT)
      execute_process(COMMAND brew --prefix libomp OUTPUT_VARIABLE _brew_libomp
                      OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
      if(_brew_libomp)
        set(OpenMP_ROOT "${_brew_libomp}")
      endif()
    endif()
    find_package(OpenMP)
    if(OpenMP_CXX_FOUND)
      target_link_libraries(prs_erosion_core PUBLIC OpenMP::OpenMP_CXX)
      set(PRS_OPENMP_AKTIVAN TRUE)
      message(STATUS "OpenMP: UKLJUCEN (${OpenMP_CXX_FLAGS})")
    endif()
  endif()
endif()
if(NOT PRS_OPENMP_AKTIVAN)
  if(MSVC)
    target_compile_options(prs_erosion_core PUBLIC /wd4068) # "unknown pragma" za #pragma omp
  else()
    target_compile_options(prs_erosion_core PUBLIC -Wno-unknown-pragmas)
  endif()
  message(STATUS "OpenMP: iskljucen - program radi serijski (ponasanje faze 2)")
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
set(PRS_RENDERER_GIT_TAG "main" CACHE STRING "Grana, tag ili commit renderera")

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
  # Fotografske teksture tla (trava, zemlja, šljunak, kamen, nanos). Ako ih renderer nema, sam napravi zamjenske.
  get_target_property(_prs_renderer_root RendererLib RENDERER_ROOT_DIR)
  if(EXISTS "${_prs_renderer_root}/assets/textures/terrain")
    add_custom_command(TARGET prs_erosion POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory "${_prs_renderer_root}/assets/textures/terrain"
              "${_prs_renderer_runtime}/assets/textures/terrain"
      COMMENT "Kopiram teksture terena u ${_prs_renderer_runtime}"
    )
  endif()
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
    tests/LocalSteppingTests.cpp
    tests/TerrainMetadataTests.cpp
    tests/TerrainReceiverTests.cpp
    tests/ErosionMaskTests.cpp
  )
  target_link_libraries(prs_erosion_tests PRIVATE prs_erosion_core)
  # Radni folder = korijen projekta, da testovi nađu assets/heightmaps (primjeri height mapa).
  add_test(NAME erosion_tests COMMAND prs_erosion_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endif()


# ---------------------------------------------------------------- Windows: biblioteke pored programa
# Posto se runtime vezuje dinamicki, Windows biblioteke trazi prvo pored .exe-a, pa tek onda kroz PATH.
# Program pokrenut ispod profilera ili prenesen na drugi racunar tada cesto ne krene. Zato se ono sto se
# da pronaci kopira pored programa odmah po prevodjenju.
# Na macOS-u i Linuxu ovo nije potrebno: puna putanja do libomp.dylib / libomp.so upisuje se u sam program.
if(WIN32)
  set(_prs_exe prs_erosion)
  if(PRS_BUILD_TESTS)
    list(APPEND _prs_exe prs_erosion_tests)
  endif()

  # 1) DLL-ovi uvezenih ciljeva (npr. kad se OpenMP nadje preko find_package).
  if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.21)
    foreach(_tgt IN LISTS _prs_exe)
      add_custom_command(TARGET ${_tgt} POST_BUILD
        COMMAND "$<$<BOOL:$<TARGET_RUNTIME_DLLS:${_tgt}>>:${CMAKE_COMMAND};-E;copy_if_different;$<TARGET_RUNTIME_DLLS:${_tgt}>;$<TARGET_FILE_DIR:${_tgt}>>"
        COMMAND_EXPAND_LISTS)
    endforeach()
  endif()

  # 2) Uz /openmp:llvm runtime NE dolazi preko uvezenog cilja, nego ga kompajler sam ulinka, pa ga gornji
  #    korak ne vidi. DLL je nađen u odjeljku OpenMP (PRS_LIBOMP_DLL) i kopira se pored programa.
  if(MSVC AND PRS_OPENMP_AKTIVAN AND PRS_LIBOMP_DLL)
    foreach(_tgt IN LISTS _prs_exe)
      add_custom_command(TARGET ${_tgt} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PRS_LIBOMP_DLL}" "$<TARGET_FILE_DIR:${_tgt}>")
    endforeach()
    message(STATUS "OpenMP DLL: kopira se pored programa (${PRS_LIBOMP_DLL})")
  endif()
endif()
