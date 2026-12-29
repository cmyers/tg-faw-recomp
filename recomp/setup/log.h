/* log.h: the log and the fatal error of the setup files (lg, die: defined in tgsetup.c) */
#ifndef TG_LOG_H
#define TG_LOG_H
void lg(const char *fmt, ...);
void die(const char *fmt, ...);
#endif
