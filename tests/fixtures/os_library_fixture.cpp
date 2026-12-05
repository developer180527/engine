// os_library_fixture: the smallest shared library, for os_contract_test's
// engine::os::openLibrary / librarySymbol.
#if defined(_WIN32)
#  define OS_FIXTURE_EXPORT extern "C" __declspec(dllexport)
#else
#  define OS_FIXTURE_EXPORT extern "C" __attribute__((visibility("default")))
#endif

OS_FIXTURE_EXPORT int os_fixture_answer() { return 42; }
