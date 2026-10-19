#include "applog.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/rtc.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "paths.h"

static int log_on = 1;

void afv_log_enable(int on) { log_on = on; }

void afv_log(const char *fmt, ...)
{
    char line[AFV_LOG_LINE];
    SceDateTime t;
    SceIoStat st;
    va_list ap;
    SceUID fd;
    int n;
    if (!log_on)
        return;
    memset(&t, 0, sizeof(t));
    sceRtcGetCurrentClockLocalTime(&t);
    n = snprintf(line, sizeof(line), "%04d-%02d-%02d %02d:%02d:%02d ", t.year, t.month, t.day, t.hour, t.minute,
                 t.second);
    if (n < 0 || n >= (int)sizeof(line) - 2)
        n = 0;
    va_start(ap, fmt);
    vsnprintf(line + n, sizeof(line) - (size_t)n - 1, fmt, ap);
    va_end(ap);
    n = (int)strlen(line);
    line[n++] = '\n';
    memset(&st, 0, sizeof(st));
    if (sceIoGetstat(AFV_APP_LOG, &st) >= 0 && st.st_size + n > AFV_LOG_CAP) {
        sceIoRemove(AFV_APP_LOG_OLD);
        sceIoRename(AFV_APP_LOG, AFV_APP_LOG_OLD);
    } else if (sceIoGetstat(AFV_APP_PRIVATE, &st) < 0) {
        sceIoMkdir("ux0:data", 0777); /* each fails when it is there */
        sceIoMkdir(AFV_APP_ROOT, 0777);
        sceIoMkdir(AFV_APP_PRIVATE, 0777);
    }
    if ((fd = sceIoOpen(AFV_APP_LOG, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0666)) >= 0) {
        sceIoWrite(fd, line, (SceSize)n);
        sceIoClose(fd);
    }
}
