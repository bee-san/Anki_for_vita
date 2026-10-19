/* The app's log, AFV_APP_LOG (src/app/paths.h: private/log.txt): one line per event, each with the
 * Vita's local time, appended in one write and the file closed at once, so a crash keeps every line
 * before it. At AFV_LOG_CAP the file becomes AFV_APP_LOG_OLD (the one before goes) and a new one starts:
 * two files at most, 2 MiB together.
 *
 * What it never holds (bee-san/Anki_for_vita#1, security): a user name, a password, a host key, a
 * session key, a server's path, port or user part (a host name at most: src/core/account.h
 * afv_endpoint_host), card text, vocabulary or a file name of a note or a medium. Lines say what
 * happened with numbers: "sync: rc=0 outcome=1 added=3 ...". As Rubi_for_vita's settings/applog.c
 * (third_party/README.md), without its batches. */
#ifndef AFV_APPLOG_H
#define AFV_APPLOG_H

#define AFV_LOG_CAP (1024 * 1024)
#define AFV_LOG_LINE 300 /* a line at most, its time and line break included; longer ones are cut */

/* On by default; off: nothing is written (the host tests' own switch). */
void afv_log_enable(int on);
void afv_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
