// Force-included into every translation unit (and library) by platformio.ini
// with `-include`. Do not include this file directly.
//
// MicroOcpp 1.2.0 still calls the ArduinoJson v6 API, which v7 marks
// deprecated. That is about 355 warnings, which bury real ones in CI's gcc
// problem matcher. ArduinoJson only defines ARDUINOJSON_DEPRECATED when it is
// not already defined, so an empty definition here silences them.
//
// This used to be `-D ARDUINOJSON_DEPRECATED\\(msg\\)=` in build_flags. A
// function-like macro cannot be passed on the command line portably: on
// Windows PlatformIO turns the backslashes into `/` and gcc fails with
// "expected unqualified-id before '/' token", and an unescaped `(` breaks the
// POSIX shell. A header path needs no escaping on either.
#pragma once

#ifndef ARDUINOJSON_DEPRECATED
#define ARDUINOJSON_DEPRECATED(msg)
#endif
