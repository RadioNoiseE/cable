#define _POSIX_C_SOURCE 200112L

#include <stdio.h>
#include <time.h>

#define R return
#define C CLOCK_REALTIME

typedef char *S;

static S c(S p, S b) {
  FILE *f = fopen(p, "r");
  int v;
  S r = f && 1 == fscanf(f, "%d", &v) ? sprintf(b, "%d", v), b : "?";
  if (f)
    fclose(f);
  R r;
}

int main() {
  char d[32], b[12], n[12];
  time_t s;
  struct timespec w;
  for (;;) {
    s = time(0);
    strftime(d, 32, "%a %b %d %T", localtime(&s));
    printf("%s (Bat %s, Car %s)\n", d,
           c("/sys/class/power_supply/BAT0/capacity", b),
           c("/sys/class/net/wlp0s20f3/carrier", n));
    fflush(stdout);
    clock_gettime(C, &w);
    w = (struct timespec){w.tv_sec + 1};
    clock_nanosleep(C, TIMER_ABSTIME, &w, 0);
  }
}
