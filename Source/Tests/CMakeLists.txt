# rp 语言端到端测试：源码 -> 解析 -> 执行 -> 比较输出
find_package(GTest REQUIRED)

add_executable(RpTests
    RpTests.cpp
)

target_link_libraries(RpTests
    PRIVATE
    RpParser
    Interpreter
    GTest::gtest
    GTest::gtest_main
)

add_test(NAME RpTests COMMAND RpTests)
