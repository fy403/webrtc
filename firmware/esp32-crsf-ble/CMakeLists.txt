# ESP32-S3 CRSF over BLE 固件
# 构建：idf.py set-target esp32s3 -> idf.py build -> idf.py -p COM7 flash
cmake_minimum_required(VERSION 3.5)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(xrtc-crsf-ble)
