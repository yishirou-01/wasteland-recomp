#define _POSIX_C_SOURCE 200809L
#include <errno.h>
#include <fcntl.h>
#include <linux/uinput.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

typedef struct {
  int64_t t_launch_ms;
  int64_t dt_ms;
  int state;
  int linux_code;
  char name[32];
} RecEvent;

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) {
  (void)sig;
  g_stop = 1;
}

static int64_t mono_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000LL + (int64_t)ts.tv_nsec / 1000000LL;
}

static void emit(int fd, int type, int code, int val) {
  struct input_event ie;
  memset(&ie, 0, sizeof(ie));
  ie.type = (__u16)type;
  ie.code = (__u16)code;
  ie.value = val;
  if (write(fd, &ie, sizeof(ie)) < 0) {
    perror("write");
  }
}

static void sleep_ms(int64_t ms) {
  if (ms <= 0) return;
  struct timespec ts;
  ts.tv_sec = (time_t)(ms / 1000LL);
  ts.tv_nsec = (long)((ms % 1000LL) * 1000000LL);
  while (!g_stop) {
    int rc = clock_nanosleep(CLOCK_MONOTONIC, 0, &ts, &ts);
    if (rc == 0 || rc != EINTR) break;
  }
}

static void sleep_until_ms(int64_t target_ms) {
  struct timespec ts;
  ts.tv_sec = (time_t)(target_ms / 1000LL);
  ts.tv_nsec = (long)((target_ms % 1000LL) * 1000000LL);
  while (!g_stop) {
    int rc = clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);
    if (rc == 0 || rc != EINTR) break;
  }
}

int main(int argc, char** argv) {
  if (argc == 2 && strcmp(argv[1], "--mono-ms") == 0) {
    printf("%lld\n", (long long)mono_ms());
    return 0;
  }
  if (argc < 2 || argc > 3) {
    fprintf(stderr, "Usage: %s --mono-ms | <rec_file> [start_mono_ms]\n", argv[0]);
    return 1;
  }

  FILE* fp = fopen(argv[1], "r");
  if (!fp) {
    perror("fopen rec_file");
    return 1;
  }

  size_t cap = 1024;
  size_t count = 0;
  RecEvent* events = (RecEvent*)malloc(cap * sizeof(RecEvent));
  if (!events) {
    fclose(fp);
    return 1;
  }

  char line[256];
  while (fgets(line, sizeof(line), fp)) {
    if (line[0] == '#' || line[0] == '\n' || line[0] == '\r') continue;
    RecEvent ev;
    memset(&ev, 0, sizeof(ev));
    long long tl = 0, dt = 0;
    int st = 0, code = 0;
    if (sscanf(line, "%lld %lld %d %d %31s", &tl, &dt, &st, &code, ev.name) >= 4) {
      if (code <= 0 || code >= 250) continue;
      ev.t_launch_ms = tl;
      ev.dt_ms = dt;
      ev.state = st ? 1 : 0;
      ev.linux_code = code;
      if (count == cap) {
        cap *= 2;
        RecEvent* grown = (RecEvent*)realloc(events, cap * sizeof(RecEvent));
        if (!grown) {
          free(events);
          fclose(fp);
          return 1;
        }
        events = grown;
      }
      events[count++] = ev;
    }
  }
  fclose(fp);

  if (count == 0) {
    fprintf(stderr, "[uinput_replay] no key events found in %s\n", argv[1]);
    free(events);
    return 1;
  }

  signal(SIGINT, on_sig);
  signal(SIGTERM, on_sig);

  int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
  if (fd < 0) {
    perror("open /dev/uinput");
    free(events);
    return 1;
  }

  ioctl(fd, UI_SET_EVBIT, EV_KEY);
  ioctl(fd, UI_SET_EVBIT, EV_SYN);
  for (int code = 1; code < 249; ++code) {
    ioctl(fd, UI_SET_KEYBIT, code);
  }

  struct uinput_setup usetup;
  memset(&usetup, 0, sizeof(usetup));
  usetup.id.bustype = BUS_USB;
  usetup.id.vendor = 0x1234;
  usetup.id.product = 0x567A;
  snprintf(usetup.name, UINPUT_MAX_NAME_SIZE, "thaw-uinput-replay");
  if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
    perror("UI_DEV_CREATE");
    close(fd);
    free(events);
    return 1;
  }

  /* Wait for Wayland/SDL to bind the virtual keyboard before first event. */
  sleep_ms(1200);

  int64_t base_ms = 0;
  if (argc == 3) {
    base_ms = strtoll(argv[2], NULL, 10);
  }
  if (base_ms <= 0) {
    base_ms = mono_ms() - 1200;
  }

  fprintf(stderr, "[uinput_replay] replaying %zu events from %s (duration ~%.1fs)\n", count,
          argv[1], (double)events[count - 1].t_launch_ms / 1000.0);

  uint8_t held[256];
  memset(held, 0, sizeof(held));

  for (size_t i = 0; i < count && !g_stop; ++i) {
    int64_t target_ms = base_ms + events[i].t_launch_ms;
    int64_t now = mono_ms();
    if (target_ms > now) {
      sleep_until_ms(target_ms);
    }
    if (g_stop) break;
    emit(fd, EV_KEY, events[i].linux_code, events[i].state);
    emit(fd, EV_SYN, SYN_REPORT, 0);
    held[events[i].linux_code] = (uint8_t)events[i].state;
  }

  int released = 0;
  for (int code = 1; code < 249; ++code) {
    if (held[code]) {
      emit(fd, EV_KEY, code, 0);
      released = 1;
    }
  }
  if (released) {
    emit(fd, EV_SYN, SYN_REPORT, 0);
  }

  sleep_ms(100);
  ioctl(fd, UI_DEV_DESTROY);
  close(fd);
  free(events);
  fprintf(stderr, "[uinput_replay] done.\n");
  return 0;
}
