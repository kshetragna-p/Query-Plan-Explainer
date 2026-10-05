add_executable(qpe main.cpp)
target_link_libraries(qpe PRIVATE qpe_core)

# The PostgreSQL-side tool. A SEPARATE binary on purpose: `qpe` analyses SQL and is
# what compiles to WebAssembly; `qpe-pg` is the only thing that opens a database
# connection. Keeping them apart makes the trust boundary a property of the build
# rather than a convention someone has to remember. See SECURITY.md.
add_executable(qpe-pg pgtool.cpp)
target_link_libraries(qpe-pg PRIVATE qpe_core)
