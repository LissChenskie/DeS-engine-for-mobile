# The launcher's choice of a Vulkan driver (README.md). vk_driver_open.cpp goes into libmain.so
# (project/CMakeLists.txt); the two hook libraries go into
# the APK beside it (build_apk.sh) and are opened only when another driver than the phone's is chosen.
add_library(des_linkernsbypass STATIC linkernsbypass/android_linker_ns.cpp linkernsbypass/elf_soname_patcher.cpp)
set_target_properties(des_linkernsbypass PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(des_linkernsbypass PUBLIC android dl)
add_library(hook_impl SHARED hook_impl.cpp)
target_link_libraries(hook_impl PRIVATE des_linkernsbypass log)
add_library(main_hook SHARED main_hook.c)
target_link_libraries(main_hook PRIVATE hook_impl)
target_link_options(main_hook PRIVATE -Wl,-z,global)
foreach(t hook_impl main_hook)
    target_link_options(${t} PRIVATE -Wl,-z,max-page-size=16384 -Wl,-s)
    set_target_properties(${t} PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden
                          LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/hooks)
endforeach()
