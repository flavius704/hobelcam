# SPDX-License-Identifier: EUPL-1.2
hobel_module(proto SOURCES frame.cpp frame.h message.cpp message.h
    DEPENDS Qt6::Core hobel_doc hobel_json)
