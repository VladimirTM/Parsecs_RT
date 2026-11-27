#ifndef CHECK_H
#define CHECK_H
#include <stdio.h>
extern int checks, failures;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define TEST(name) static void name(void)
#define RUN(name) do { int f0 = failures; name(); printf("%s %s\n", failures == f0 ? "PASS" : "FAIL", #name); } while (0)
#endif
