# SPDX-License-Identifier: EUPL-1.2
if(WIN32)
  set(system private_dir_windows.cpp)
else()
  set(system private_dir_unix.cpp)
endif()
hobel_module(proto SOURCES frame.cpp frame.h message.cpp message.h view.cpp view.h
    host_finder.cpp host_finder.h private_dir.h ${system} project_path.cpp project_path.h registry.cpp registry.h
    test_folder.h
    DEPENDS Qt6::Core Qt6::Network hobel_doc hobel_json)
set_target_properties(hobel_proto PROPERTIES AUTOMOC ON)
