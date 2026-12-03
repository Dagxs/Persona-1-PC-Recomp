cmake_minimum_required(VERSION 3.20)
project(persona1 C)

# gen/ is produced by tools/recomp.py from the player's own Persona.exe (never committed).
if(NOT EXISTS ${CMAKE_SOURCE_DIR}/gen/table.c)
  message(FATAL_ERROR "gen/ is missing: run  python -I tools/recomp.py data/Persona.exe gen")
endif()

if(WIN32)
  set(SDL3_ROOT "C:/msys64/clang64" CACHE PATH "SDL3 install prefix")
else()
  set(SDL3_ROOT "/usr" CACHE PATH "SDL3 install prefix")
endif()
find_path(SDL3_INCLUDE SDL3/SDL.h HINTS ${SDL3_ROOT}/include)
find_library(SDL3_LIB NAMES SDL3 SDL3.dll HINTS ${SDL3_ROOT}/lib)

file(GLOB GEN_SRC ${CMAKE_SOURCE_DIR}/gen/*.c)
file(GLOB RT_SRC ${CMAKE_SOURCE_DIR}/runtime/*.c)

set(WARN_OFF -Wno-unused-label -Wno-unused-variable -Wno-parentheses-equality -Wno-unused-value
             -Wno-unused-but-set-variable -Wno-misleading-indentation)
# The generated code is big and simple: -O1 compiles much faster than -O2 at little cost.
set_source_files_properties(${GEN_SRC} PROPERTIES COMPILE_OPTIONS "-O1;${WARN_OFF}")

# the port's own icon as persona1.exe's file icon, when recomp.py found one in Persona.exe
set(ICON_SRC)
if(WIN32 AND EXISTS ${CMAKE_SOURCE_DIR}/gen/icon.rc)
  enable_language(RC)
  set(ICON_SRC ${CMAKE_SOURCE_DIR}/gen/icon.rc)
endif()

add_executable(persona1 ${GEN_SRC} ${RT_SRC} ${ICON_SRC})
target_include_directories(persona1 PRIVATE runtime gen ${SDL3_INCLUDE})
target_compile_options(persona1 PRIVATE -std=gnu11 -fno-strict-aliasing -fwrapv -g ${WARN_OFF})
target_link_libraries(persona1 PRIVATE ${SDL3_LIB} m)
if(WIN32)
  # deep guest call chains run on the host stack
  target_link_options(persona1 PRIVATE -Wl,--stack,67108864)
  # a window-only program: no console window (messages go to game.log; runtime/crashlog.c).
  # -DP1_CONSOLE=ON brings the console back for debugging.
  option(P1_CONSOLE "open a console window beside the game" OFF)
  if(NOT P1_CONSOLE)
    target_link_options(persona1 PRIVATE -mwindows)
  endif()
  add_custom_command(TARGET persona1 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${SDL3_ROOT}/bin/SDL3.dll $<TARGET_FILE_DIR:persona1>)
endif()
