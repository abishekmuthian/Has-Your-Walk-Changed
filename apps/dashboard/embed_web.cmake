# Writes OUT, a header with INDEX and APP as raw string literals (cmake -P).
file(READ ${INDEX} index)
file(READ ${APP} app)
foreach(text index app)
    string(FIND "${${text}}" ")GAITWEB\"" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "${text} contains the raw string delimiter")
    endif()
endforeach()
file(WRITE ${OUT} "// Made by embed_web.cmake from apps/dashboard/web/; do not edit.\n#pragma once\nnamespace web_assets {\n"
    "inline const char* const kIndexHtml = R\"GAITWEB(${index})GAITWEB\";\n"
    "inline const char* const kAppJs = R\"GAITWEB(${app})GAITWEB\";\n}\n")
