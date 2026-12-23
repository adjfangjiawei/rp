add_library(Interpreter STATIC
    Interpreter.cpp
)

target_include_directories(Interpreter
    PUBLIC
    ${RP_INCLUDE_DIR}
)

target_link_libraries(Interpreter
    PUBLIC
    Diagnostic
)
