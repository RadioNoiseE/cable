#define _POSIX_C_SOURCE 200112L
#include <stdio.h>
#include <time.h>

static int cat(const char *path, int *out) {
  FILE *f = fopen(path, "r");
  if (!f)
    return 0;
  int ok = fscanf(f, "%d", out) == 1;
  fclose(f);
  return ok;
}

static const char *fmt(char *buf, size_t len, int ok, int v) {
  if (ok)
    snprintf(buf, len, "%d", v);
  else
    snprintf(buf, len, "?");
  return buf;
}

int main(void) {
  char date[64], bat[16], car[16];
  struct timespec wake;
  int v;

  for (;;) {
    time_t now = time(NULL);
    strftime(date, sizeof(date), "%a %b %d %T", localtime(&now));

    int bat_ok = cat("/sys/class/power_supply/BAT0/capacity", &v);
    fmt(bat, sizeof(bat), bat_ok, v);

    int car_ok = cat("/sys/class/net/wlan0/carrier", &v);
    fmt(car, sizeof(car), car_ok, v);

    printf("%s (Bat %s, Car %s)\n", date, bat, car);
    fflush(stdout);

    clock_gettime(CLOCK_REALTIME, &wake);
    wake.tv_sec += 1;
    wake.tv_nsec = 0;
    clock_nanosleep(CLOCK_REALTIME, TIMER_ABSTIME, &wake, NULL);
  }
}
