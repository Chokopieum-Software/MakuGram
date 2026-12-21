# Boost.Regex is header-only in the pinned builder. CMake 3.26's FindBoost
# still searches for a binary library when asked for the regex component.
if (Boost_FIND_COMPONENTS STREQUAL "regex")
    set(Boost_FIND_COMPONENTS "")
    include("${CMAKE_ROOT}/Modules/FindBoost.cmake")
    find_path(BOOST_REGEX_INCLUDE_DIR boost/regex.hpp REQUIRED)
    add_library(Boost::regex INTERFACE IMPORTED)
    target_include_directories(Boost::regex INTERFACE "${BOOST_REGEX_INCLUDE_DIR}")
else()
    include("${CMAKE_ROOT}/Modules/FindBoost.cmake")
endif()
