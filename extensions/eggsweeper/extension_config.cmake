duckdb_extension_load(eggsweeper
    SOURCE_DIR ${CMAKE_CURRENT_LIST_DIR}
)

duckdb_extension_statically_link(eggsweeper)
