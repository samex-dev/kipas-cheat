// language: C++ header, file: klog.hpp
// One job: prove the dylib is alive on-device without a debugger.
// The file lands in the app's Documents folder, which the IPA is built to expose in the
// Files app (UIFileSharingEnabled + LSSupportsOpeningDocumentsInPlace).
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// The printf attribute is not decoration: without it the compiler cannot check the format
// string against the arguments, and a %llx with one argument too few ships silently.
void kipas_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif
