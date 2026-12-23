# target_sources(frontend
#     PRIVATE
#     ${CMAKE_CURRENT_SOURCE_DIR}/Parser.cpp
#     ${CMAKE_CURRENT_SOURCE_DIR}/ExprParser.cpp
#     ${CMAKE_CURRENT_SOURCE_DIR}/InitializerParser.cpp
#     ${CMAKE_CURRENT_SOURCE_DIR}/StmtParser.cpp
#     ${CMAKE_CURRENT_SOURCE_DIR}/TypeParser.cpp
# )

# target_include_directories(frontend
#     PRIVATE
#     ${CMAKE_CURRENT_SOURCE_DIR}
# )
add_library(Parser INTERFACE)
# add_subdirectory(AST)
# add_subdirectory(ClassDecl)
add_subdirectory(Lexer)
# add_subdirectory(VarDecl)

target_link_libraries(Parser INTERFACE Lexer)

# rp 语言的语法分析器
# 不链接 Lexer 聚合目标：其中的 LexerTrace 会替换全局 operator delete，导致程序中止
add_library(RpParser STATIC
    Parser.cpp
)

target_include_directories(RpParser
    PUBLIC
    ${RP_INCLUDE_DIR}
)

target_link_libraries(RpParser
    PUBLIC
    MainLexer
    LexerLiterals
    LexerToken
    LexerUnicode
    Diagnostic
)

