add_executable(test_core test_core.c)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(test_core PRIVATE -Wall -Wextra)
endif()
target_link_libraries(test_core PRIVATE rtmc)
if(NOT WIN32)
  target_link_libraries(test_core PRIVATE pthread)
endif()
add_test(NAME core COMMAND test_core)
set_tests_properties(core PROPERTIES TIMEOUT 120)

# Data ports against C++ InPort<TimedLong> / OutPort<TimedLong> in the same
# process. cxx_peer.cpp is the C++ side, built on OpenRTM directly.
add_executable(test_dataport test_dataport.c cxx_peer.cpp)
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(test_dataport PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra>)
endif()
target_include_directories(test_dataport PRIVATE ${OPENRTM_INCLUDE_DIRS})
target_compile_options(test_dataport PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${OPENRTM_CFLAGS}>)
target_link_directories(test_dataport PRIVATE ${OPENRTM_LIBRARY_DIRS})
target_link_libraries(test_dataport PRIVATE rtmc ${OPENRTM_LIBRARIES})
if(NOT WIN32)
  target_link_libraries(test_dataport PRIVATE pthread)
endif()
add_test(NAME dataport COMMAND test_dataport)
set_tests_properties(dataport PROPERTIES TIMEOUT 180)

# Service ports against a C++ RtmcTest::Calc provider and consumer.
# service_peer.cpp is built on stubs that the ORB's IDL compiler makes from
# idl/RtmcTest.idl.
set(RTMC_TEST_IDL ${CMAKE_CURRENT_SOURCE_DIR}/idl/RtmcTest.idl)
set(RTMC_IDL_OUT ${CMAKE_CURRENT_BINARY_DIR}/idl)
file(MAKE_DIRECTORY ${RTMC_IDL_OUT})
if(OPENRTM_ORB STREQUAL "rustorb")
  find_program(RTMC_IDLC rustorb-idl REQUIRED)
  set(RTMC_IDL_SOURCES ${RTMC_IDL_OUT}/RtmcTestRC.cc)
  set(RTMC_IDL_OUTPUTS ${RTMC_IDL_OUT}/RtmcTestRC.h ${RTMC_IDL_SOURCES})
  set(RTMC_IDL_FLAGS -bcxx)
else()
  find_program(RTMC_IDLC NAMES ${OPENRTM_IDLC} omniidl REQUIRED)
  set(RTMC_IDL_SOURCES ${RTMC_IDL_OUT}/RtmcTestSK.cc ${RTMC_IDL_OUT}/RtmcTestDynSK.cc)
  set(RTMC_IDL_OUTPUTS ${RTMC_IDL_OUT}/RtmcTest.hh ${RTMC_IDL_SOURCES})
  set(RTMC_IDL_FLAGS -bcxx -Wba)
endif()
add_custom_command(
  OUTPUT ${RTMC_IDL_OUTPUTS}
  COMMAND ${RTMC_IDLC} ${RTMC_IDL_FLAGS} ${RTMC_TEST_IDL}
  DEPENDS ${RTMC_TEST_IDL}
  WORKING_DIRECTORY ${RTMC_IDL_OUT}
  COMMENT "Compiling RtmcTest.idl with ${RTMC_IDLC}")

add_executable(test_service test_service.c service_peer.cpp cxx_peer.cpp
  ${RTMC_IDL_SOURCES})
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(test_service PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall -Wextra>)
endif()
target_include_directories(test_service PRIVATE ${OPENRTM_INCLUDE_DIRS} ${RTMC_IDL_OUT})
target_compile_options(test_service PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${OPENRTM_CFLAGS}>)
target_link_directories(test_service PRIVATE ${OPENRTM_LIBRARY_DIRS})
target_link_libraries(test_service PRIVATE rtmc ${OPENRTM_LIBRARIES})
if(NOT WIN32)
  target_link_libraries(test_service PRIVATE pthread m)
endif()
add_test(NAME service COMMAND test_service)

# The CDR helpers alone, without OpenRTM.
add_executable(test_typecode test_typecode.cpp ../src/typecode_default.cpp)
target_include_directories(test_typecode PRIVATE ../src)
add_test(NAME typecode COMMAND test_typecode)
set_tests_properties(service PROPERTIES TIMEOUT 180)

# Released OpenRTM-aist (2.0.x, 2.1.0) is told apart from current master by
# the OutPortBase::init feature test in the top-level CMakeLists.txt. On a
# release the tests keep the manager's CORBA servant (Manager::shutdown
# fails without it) and skip big-endian push connectors and pull over
# shared memory, which do not work there.
if(RTMC_OUTPORT_INIT_VIRTUAL)
  set(RTMC_TEST_CORBA_SERVANT NO)
else()
  set(RTMC_TEST_CORBA_SERVANT YES)
  target_compile_definitions(test_dataport PRIVATE RTMC_TEST_BIG_ENDIAN=0 RTMC_TEST_PULL_SHARED_MEMORY=0)
endif()
foreach(t test_core test_dataport test_service)
  target_compile_definitions(${t} PRIVATE RTMC_TEST_CORBA_SERVANT="${RTMC_TEST_CORBA_SERVANT}")
endforeach()
