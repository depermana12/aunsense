cmake_minimum_required(VERSION 3.16)
project(attendance_rules_tests C)

enable_testing()
add_executable(attendance_rules_test
  attendance_rules_test.c
  ../../components/storage/attendance_rules.c)
target_include_directories(attendance_rules_test PRIVATE
  ../../components/storage/include)
add_test(NAME attendance_rules COMMAND attendance_rules_test)
