
add_subdirectory(driver)
if(NOT ARCH STREQUAL "i386")
    add_subdirectory(umd)
endif()
add_subdirectory(user)
