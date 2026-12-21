# Stop Minecraft Education if running so Horizon.dll is not locked
execute_process(
    COMMAND taskkill /F /IM Minecraft.Windows.exe
    RESULT_VARIABLE kill_res
    OUTPUT_QUIET
    ERROR_QUIET
)
if(kill_res EQUAL 0)
    message(STATUS "Closed Minecraft.Windows.exe, waiting for file handles to release...")
endif()

get_filename_component(DST_DIR "${DST}" DIRECTORY)
file(MAKE_DIRECTORY "${DST_DIR}")

set(copy_res "not attempted")
foreach(attempt RANGE 1 10)
    file(COPY_FILE "${SRC}" "${DST}" RESULT copy_res)
    if(copy_res EQUAL 0)
        break()
    endif()
    execute_process(
        COMMAND cmd /c "ping -n 2 127.0.0.1 >NUL"
        OUTPUT_QUIET
        ERROR_QUIET
    )
endforeach()

if(NOT copy_res EQUAL 0)
    message(FATAL_ERROR "Failed to deploy ${SRC} -> ${DST}: ${copy_res}")
endif()
message(STATUS "Deployed ${SRC} -> ${DST}")
