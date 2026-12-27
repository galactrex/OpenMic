# omtune: the Auto button's decisions. Its own library, so the filter DLL never carries it.
add_library(omtune STATIC
    listen.cpp
    tune.cpp
)
target_link_libraries(omtune PUBLIC omdsp)
