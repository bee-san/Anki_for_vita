/* The build's flavour (vita/CMakeLists.txt AFV_FLAVOUR): the release (the default), or the owner's test
 * build (AFV_TEST_BUILD, its tag in AFV_TEST_TAG, "test.1"): a debug build that says so in its version,
 * logs verbosely to ROOT/log.txt (never a password, host key, user name, card text or vocabulary), and
 * has the Self-test page with Export logs. */
#ifndef AFV_FLAVOUR_H
#define AFV_FLAVOUR_H

#include "engine.h"

/* The version shown is AFV_APP_VERSION, the whole build's (src/core/engine.h, overridable): the test build
 * gives its own, "0.1.0-test.1" (vita/CMakeLists.txt, host/tests/CMakeLists.txt), so the engine's
 * interface.json and every page say the same. */
#define AFV_BUILD_VERSION AFV_APP_VERSION
#ifdef AFV_TEST_BUILD
#define AFV_VERBOSE 1
#else
#define AFV_VERBOSE 0
#endif

#endif
