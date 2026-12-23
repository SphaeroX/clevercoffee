idf_component_register(
    SRCS "src/protocol.cpp" "src/session.cpp" "src/scale.cpp"
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "src"
    PRIV_REQUIRES bt esp_timer)
target_compile_features(${COMPONENT_LIB} PRIVATE cxx_std_20)
