/* The build's flavour (vita/CMakeLists.txt AFV_FLAVOUR): the release (the default), or the owner's test
 * build (AFV_TEST_BUILD, its tag in AFV_TEST_TAG, "test.1"): a debug build that says so in its version,
 * logs verbosely to ROOT/log.txt (never a password, host key, user name, card text or vocabulary), and
 * has the Self-test page with Export logs. */
#ifndef AFV_FLAVOUR_H
#define AFV_FLAVOUR_H

#include "engine.h"

#ifdef AFV_TEST_BUILD
#ifndef AFV_TEST_TAG
#define AFV_TEST_TAG "test.1"
#endif
#define AFV_BUILD_VERSION AFV_APP_VERSION "-" AFV_TEST_TAG
#define AFV_VERBOSE 1
#else
#define AFV_BUILD_VERSION AFV_APP_VERSION
#define AFV_VERBOSE 0
#endif

#endif
