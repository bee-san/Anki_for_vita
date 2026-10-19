/* Host-only SceIme values (psp2/libime.h): the keyboard's types and options, the SDK's numbers. */
#ifndef AFV_TEST_LIBIME_H
#define AFV_TEST_LIBIME_H
enum { SCE_IME_TYPE_DEFAULT = 0, SCE_IME_TYPE_BASIC_LATIN = 1, SCE_IME_TYPE_NUMBER = 2,
       SCE_IME_TYPE_EXTENDED_NUMBER = 3, SCE_IME_TYPE_URL = 4, SCE_IME_TYPE_MAIL = 5 };
enum { SCE_IME_OPTION_MULTILINE = 0x01, SCE_IME_OPTION_NO_AUTO_CAPITALIZATION = 0x02,
       SCE_IME_OPTION_NO_ASSISTANCE = 0x04 };
#endif
