// Minimal uinput keyboard helper: sends a sequence of key taps.
#include <fcntl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int emit(int fd, int type, int code, int value) {
  struct input_event ev;
  memset(&ev, 0, sizeof(ev));
  ev.type = type;
  ev.code = code;
  ev.value = value;
  return write(fd, &ev, sizeof(ev)) == sizeof(ev) ? 0 : -1;
}

static void tap(int fd, int code) {
  emit(fd, EV_KEY, code, 1);
  emit(fd, EV_SYN, SYN_REPORT, 0);
  usleep(80000);
  emit(fd, EV_KEY, code, 0);
  emit(fd, EV_SYN, SYN_REPORT, 0);
  usleep(120000);
}

int main(int argc, char** argv) {
  int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
  if (fd < 0) { perror("open /dev/uinput"); return 1; }
  ioctl(fd, UI_SET_EVBIT, EV_KEY);
  ioctl(fd, UI_SET_EVBIT, EV_SYN);
  int keys[] = {KEY_ENTER, KEY_KPENTER, KEY_DOWN, KEY_UP, KEY_LEFTALT, KEY_TAB, KEY_ESC, KEY_W, KEY_A, KEY_S, KEY_D, KEY_SPACE};
  for (unsigned i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) ioctl(fd, UI_SET_KEYBIT, keys[i]);
  struct uinput_setup setup;
  memset(&setup, 0, sizeof(setup));
  snprintf(setup.name, UINPUT_MAX_NAME_SIZE, "thaw-test-keyboard");
  setup.id.bustype = BUS_USB;
  setup.id.vendor = 0x1234;
  setup.id.product = 0x5678;
  setup.id.version = 1;
  if (ioctl(fd, UI_DEV_SETUP, &setup) < 0) { perror("UI_DEV_SETUP"); return 1; }
  if (ioctl(fd, UI_DEV_CREATE) < 0) { perror("UI_DEV_CREATE"); return 1; }
  sleep(1);
  const char* mode = argc > 1 ? argv[1] : "enter";
  if (strcmp(mode, "skate") == 0) {
    emit(fd, EV_KEY, KEY_W, 1);
    emit(fd, EV_SYN, SYN_REPORT, 0);
    sleep(1);
    emit(fd, EV_KEY, KEY_SPACE, 1);
    emit(fd, EV_SYN, SYN_REPORT, 0);
    usleep(80000);
    emit(fd, EV_KEY, KEY_SPACE, 0);
    emit(fd, EV_SYN, SYN_REPORT, 0);
    sleep(2);
    emit(fd, EV_KEY, KEY_W, 0);
    emit(fd, EV_SYN, SYN_REPORT, 0);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "space") == 0) {
    tap(fd, KEY_SPACE);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "w_enter") == 0) {
    tap(fd, KEY_W);
    usleep(500000);
    tap(fd, KEY_ENTER);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "w") == 0) {
    tap(fd, KEY_W);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "s") == 0) {
    tap(fd, KEY_S);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "s_space") == 0) {
    tap(fd, KEY_S);
    usleep(500000);
    tap(fd, KEY_SPACE);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "up") == 0) {
    tap(fd, KEY_UP);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "alttab") == 0) {
    emit(fd, EV_KEY, KEY_LEFTALT, 1); emit(fd, EV_SYN, SYN_REPORT, 0);
    tap(fd, KEY_TAB);
    emit(fd, EV_KEY, KEY_LEFTALT, 0); emit(fd, EV_SYN, SYN_REPORT, 0);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "menu_load") == 0) {
    tap(fd, KEY_ENTER);
    sleep(2);
    tap(fd, KEY_UP);
    sleep(1);
    tap(fd, KEY_ENTER);
    sleep(8);
    tap(fd, KEY_ENTER);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "s_enter") == 0) {
    tap(fd, KEY_S);
    usleep(500000);
    tap(fd, KEY_ENTER);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "down2_enter") == 0) {
    tap(fd, KEY_DOWN);
    tap(fd, KEY_DOWN);
    usleep(500000);
    tap(fd, KEY_ENTER);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "down_enter") == 0) {
    tap(fd, KEY_DOWN);
    usleep(500000);
    tap(fd, KEY_ENTER);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "up_enter") == 0) {
    tap(fd, KEY_UP);
    usleep(500000);
    tap(fd, KEY_ENTER);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "a") == 0) {
    tap(fd, KEY_A);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "d") == 0) {
    tap(fd, KEY_D);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "enter") == 0) {
    tap(fd, KEY_ENTER);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  if (strcmp(mode, "alttab_enter") == 0) {
    emit(fd, EV_KEY, KEY_LEFTALT, 1); emit(fd, EV_SYN, SYN_REPORT, 0);
    tap(fd, KEY_TAB);
    emit(fd, EV_KEY, KEY_LEFTALT, 0); emit(fd, EV_SYN, SYN_REPORT, 0);
    usleep(700000);
    tap(fd, KEY_ENTER);
    sleep(1);
    ioctl(fd, UI_DEV_DESTROY);
    close(fd);
    return 0;
  }
  fprintf(stderr, "Unknown mode: %s\n", mode);
  ioctl(fd, UI_DEV_DESTROY);
  close(fd);
  return 1;
}
