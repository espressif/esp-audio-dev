cmake_minimum_required(VERSION 3.16)

if(EXISTS "$ENV{IDF_PATH}/tools/unit-test-app/components")
    list(APPEND EXTRA_COMPONENT_DIRS "$ENV{IDF_PATH}/tools/unit-test-app/components")
endif()
list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../..")

set(COMPONENTS main)
set(ESP_CODEC_DEV_STRICT_WARNINGS ON)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(codec_dev_uac_test)
