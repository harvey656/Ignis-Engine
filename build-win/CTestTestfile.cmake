# CMake generated Testfile for 
# Source directory: /home/user/Ignis-Engine
# Build directory: /home/user/Ignis-Engine/build-win
# 
# This file includes the relevant testing commands required for 
# testing this directory and lists subdirectories to be tested as well.
add_test([=[jobs]=] "/home/user/Ignis-Engine/tools/run-wine.sh" "/home/user/Ignis-Engine/build-win/test_jobs.exe")
set_tests_properties([=[jobs]=] PROPERTIES  _BACKTRACE_TRIPLES "/home/user/Ignis-Engine/CMakeLists.txt;109;add_test;/home/user/Ignis-Engine/CMakeLists.txt;0;")
add_test([=[ecs]=] "/home/user/Ignis-Engine/tools/run-wine.sh" "/home/user/Ignis-Engine/build-win/test_ecs.exe")
set_tests_properties([=[ecs]=] PROPERTIES  _BACKTRACE_TRIPLES "/home/user/Ignis-Engine/CMakeLists.txt;109;add_test;/home/user/Ignis-Engine/CMakeLists.txt;0;")
add_test([=[scene]=] "/home/user/Ignis-Engine/tools/run-wine.sh" "/home/user/Ignis-Engine/build-win/test_scene.exe")
set_tests_properties([=[scene]=] PROPERTIES  _BACKTRACE_TRIPLES "/home/user/Ignis-Engine/CMakeLists.txt;109;add_test;/home/user/Ignis-Engine/CMakeLists.txt;0;")
add_test([=[render_graph]=] "/home/user/Ignis-Engine/tools/run-wine.sh" "/home/user/Ignis-Engine/build-win/test_render_graph.exe")
set_tests_properties([=[render_graph]=] PROPERTIES  _BACKTRACE_TRIPLES "/home/user/Ignis-Engine/CMakeLists.txt;109;add_test;/home/user/Ignis-Engine/CMakeLists.txt;0;")
add_test([=[abi]=] "/home/user/Ignis-Engine/tools/run-wine.sh" "/home/user/Ignis-Engine/build-win/test_abi.exe")
set_tests_properties([=[abi]=] PROPERTIES  _BACKTRACE_TRIPLES "/home/user/Ignis-Engine/CMakeLists.txt;109;add_test;/home/user/Ignis-Engine/CMakeLists.txt;0;")
add_test([=[d3d12]=] "/home/user/Ignis-Engine/tools/run-wine.sh" "/home/user/Ignis-Engine/build-win/test_d3d12.exe")
set_tests_properties([=[d3d12]=] PROPERTIES  SKIP_RETURN_CODE "77" TIMEOUT "300" _BACKTRACE_TRIPLES "/home/user/Ignis-Engine/CMakeLists.txt;137;add_test;/home/user/Ignis-Engine/CMakeLists.txt;0;")
add_test([=[d3d12_window]=] "/home/user/Ignis-Engine/tools/run-wine.sh" "/home/user/Ignis-Engine/build-win/test_d3d12_window.exe")
set_tests_properties([=[d3d12_window]=] PROPERTIES  SKIP_RETURN_CODE "77" TIMEOUT "300" _BACKTRACE_TRIPLES "/home/user/Ignis-Engine/CMakeLists.txt;143;add_test;/home/user/Ignis-Engine/CMakeLists.txt;0;")
subdirs("_deps/sdl3-build")
