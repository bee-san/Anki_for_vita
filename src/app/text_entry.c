#include "text_entry.h"

#include <psp2/ime_dialog.h>
#include <psp2/libime.h>
#include <psp2/sysmodule.h>
#include <stdint.h>
#include <string.h>

#include "errors.h"
#include "secure_wipe.h"
#include "utf.h"

#define TITLE_CHARS 64

/* text as UTF-16 in out (at most max units, then a 0): a character that does not fit is left out. */
static void to_utf16(const char *text, uint16_t *out, unsigned max)
{
    size_t at = 0, len = text ? strlen(text) : 0;
    unsigned n = 0;
    while (at < len) {
        uint32_t cp = afv_utf8_next(text, len, &at);
        if (n + (unsigned)afv_utf16_units(cp) > max)
            break;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out[n++] = (uint16_t)(0xD800 + (cp >> 10));
            out[n++] = (uint16_t)(0xDC00 + (cp & 1023));
        } else {
            out[n++] = (uint16_t)cp;
        }
    }
    out[n] = 0;
}

/* The keyboard's text (at most max units) as UTF-8 in out: its length, or -1 when it needs more than
 * cap - 1 bytes. An unpaired surrogate becomes U+FFFD. */
static int from_utf16(const uint16_t *text, unsigned max, char *out, size_t cap)
{
    size_t used = 0;
    char one[4];
    for (unsigned i = 0; i < max && text[i]; i++) {
        uint32_t cp = text[i];
        int n;
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < max && text[i + 1] >= 0xDC00 && text[i + 1] <= 0xDFFF)
            cp = 0x10000 + ((cp - 0xD800) << 10) + (uint32_t)(text[++i] - 0xDC00);
        else if (cp >= 0xD800 && cp <= 0xDFFF)
            cp = 0xFFFD;
        n = afv_utf8_encode(cp, one);
        if (used + (size_t)n + 1 > cap) {
            afv_secure_wipe(one, sizeof(one));
            return -1;
        }
        memcpy(out + used, one, (size_t)n);
        used += (size_t)n;
    }
    afv_secure_wipe(one, sizeof(one));
    out[used] = '\0';
    return (int)used;
}

int afv_text_entry(const AfvTextEntry *e, char *out, size_t cap, void (*draw)(void *ud), void *ud)
{
    uint16_t title[TITLE_CHARS + 1], initial[AFV_TEXT_ENTRY_CHARS + 1], input[AFV_TEXT_ENTRY_CHARS + 1];
    unsigned max = e->max_chars && e->max_chars <= AFV_TEXT_ENTRY_CHARS ? e->max_chars : AFV_TEXT_ENTRY_CHARS;
    int password = e->kind == AFV_TEXT_PASSWORD, own_module, rc;
    SceImeDialogParam param;
    SceImeDialogResult result;
    if (!cap)
        return AFV_E_TOO_LARGE;
    out[0] = '\0';
    memset(input, 0, sizeof(input));
    to_utf16(e->title, title, TITLE_CHARS);
    to_utf16(password ? NULL : e->initial, initial, max);
    own_module = sceSysmoduleIsLoaded(SCE_SYSMODULE_IME) < 0;
    if (own_module && (rc = sceSysmoduleLoadModule(SCE_SYSMODULE_IME)) < 0)
        goto wipe;
    sceImeDialogParamInit(&param);
    param.type = e->kind == AFV_TEXT_URL ? SCE_IME_TYPE_URL : e->kind == AFV_TEXT_MAIL ? SCE_IME_TYPE_MAIL
                                                                                      : SCE_IME_TYPE_DEFAULT;
    /* an address, a user name and a password are typed as they are: no capital first letter, and no
     * predictive text, which would learn them */
    if (e->kind != AFV_TEXT_PLAIN)
        param.option = SCE_IME_OPTION_NO_AUTO_CAPITALIZATION | SCE_IME_OPTION_NO_ASSISTANCE;
    param.dialogMode = SCE_IME_DIALOG_DIALOG_MODE_WITH_CANCEL;
    param.textBoxMode = password ? SCE_IME_DIALOG_TEXTBOX_MODE_PASSWORD : SCE_IME_DIALOG_TEXTBOX_MODE_WITH_CLEAR;
    param.title = title;
    param.maxTextLength = max;
    param.initialText = initial;
    param.inputTextBuffer = input;
    rc = sceImeDialogInit(&param);
    if (rc >= 0) {
        SceCommonDialogStatus state;
        int ended;
        while ((state = sceImeDialogGetStatus()) == SCE_COMMON_DIALOG_STATUS_RUNNING)
            draw(ud);
        memset(&result, 0, sizeof(result));
        rc = state == SCE_COMMON_DIALOG_STATUS_FINISHED ? sceImeDialogGetResult(&result) : -1;
        if (rc >= 0 && result.result < 0)
            rc = result.result;
        if (rc >= 0) {
            rc = result.button == SCE_IME_DIALOG_BUTTON_ENTER;
            if (rc && from_utf16(input, max, out, cap) < 0) {
                afv_secure_wipe(out, cap);
                rc = AFV_E_TOO_LARGE;
            }
        }
        /* the keyboard's copy goes before the dialog ends */
        afv_secure_wipe(input, sizeof(input));
        ended = sceImeDialogTerm();
        if (rc >= 0 && ended < 0) {
            afv_secure_wipe(out, cap);
            rc = ended;
        }
    }
    if (own_module)
        sceSysmoduleUnloadModule(SCE_SYSMODULE_IME);
    if (rc == 1 && !password) {
        char *trimmed = afv_java_trim(out);
        memmove(out, trimmed, strlen(trimmed) + 1);
    }
wipe:
    if (rc != 1)
        out[0] = '\0';
    afv_secure_wipe(input, sizeof(input));
    afv_secure_wipe(initial, sizeof(initial));
    return rc;
}
