/* Host-only SceImeDialog: the test scripts each dialog's reply (sdk.c). The SDK's values; the
 * parameter structure has the fields the app sets. */
#ifndef AFV_TEST_IME_DIALOG_H
#define AFV_TEST_IME_DIALOG_H
#include <stdint.h>
#include <string.h>
#include <psp2/libime.h>
typedef enum { SCE_COMMON_DIALOG_STATUS_NONE, SCE_COMMON_DIALOG_STATUS_RUNNING,
               SCE_COMMON_DIALOG_STATUS_FINISHED } SceCommonDialogStatus;
enum { SCE_IME_DIALOG_DIALOG_MODE_WITH_CANCEL = 1, SCE_IME_DIALOG_TEXTBOX_MODE_DEFAULT = 0,
       SCE_IME_DIALOG_TEXTBOX_MODE_PASSWORD = 1, SCE_IME_DIALOG_TEXTBOX_MODE_WITH_CLEAR = 2,
       SCE_IME_DIALOG_BUTTON_CLOSE = 1, SCE_IME_DIALOG_BUTTON_ENTER = 2 };
typedef struct {
    uint32_t type, option, dialogMode, textBoxMode, maxTextLength;
    const uint16_t *title;
    uint16_t *initialText, *inputTextBuffer;
} SceImeDialogParam;
typedef struct { int result, button; } SceImeDialogResult;
static inline void sceImeDialogParamInit(SceImeDialogParam *p) { memset(p, 0, sizeof(*p)); }
int sceImeDialogInit(const SceImeDialogParam *p);
SceCommonDialogStatus sceImeDialogGetStatus(void);
int sceImeDialogGetResult(SceImeDialogResult *r);
int sceImeDialogTerm(void);
#endif
