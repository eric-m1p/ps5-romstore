// Copyright (C) 2026 half144 and PS5 React contributors
// SPDX-License-Identifier: GPL-3.0-or-later
// Additional attribution term: see LICENSE-ATTRIBUTION.
//
// Starts another title for the foreground user, for Launch.title (runtime/js/native.js).
// Like pkg-installer.elf, the engine sends this program to the payload loader (127.0.0.1:9021),
// which runs it with the rest of the connection as its standard input and output.
//
// The launch call follows titlectl from ps5-mcp (GPL-3.0-or-later), whose controller comes from
// launch_app() in shsrv and sys_launch_title() in websrv by John Törnblom (ps5-payload-dev,
// GPL-3.0-or-later) and ps5-homebrew-dev-protocol (BlackBearReloaded, GPL-3.0-or-later).
//
// Request lines: "LNC1", the title ID. Answers "ok <app id hex>" or "fail <rc hex>", then exits.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct {
  uint32_t size, user_id, options;
  uint64_t crash_report;
  uint32_t flags;
} launch_context_t;

int sceUserServiceInitialize(void *);
int sceUserServiceGetForegroundUser(uint32_t *);
void sceUserServiceTerminate(void);
int sceSystemServiceLaunchApp(const char *, char **, launch_context_t *);

static int read_line(char *line, size_t capacity) {
  size_t length = 0;
  for (;;) {
    char byte;
    if (read(STDIN_FILENO, &byte, 1) != 1) return 0;
    if (byte == '\n') { line[length] = 0; return 1; }
    if (length + 1 >= capacity) return 0;
    line[length++] = byte;
  }
}

static int valid_title(const char *id) {
  if (strlen(id) != 9) return 0;
  for (int i = 0; i < 4; ++i) if (id[i] < 'A' || id[i] > 'Z') return 0;
  for (int i = 4; i < 9; ++i) if (id[i] < '0' || id[i] > '9') return 0;
  return 1;
}

int main(void) {
  char magic[8], title[16];
  if (!read_line(magic, sizeof magic) || strcmp(magic, "LNC1") || !read_line(title, sizeof title) ||
      !valid_title(title))
    return 1;

  launch_context_t context = {.size = sizeof(launch_context_t)};
  char *args[] = {0};
  int rc = sceUserServiceInitialize(0);
  if (rc == 0) rc = sceUserServiceGetForegroundUser(&context.user_id);
  if (rc == 0) rc = sceSystemServiceLaunchApp(title, args, &context);
  sceUserServiceTerminate();

  char reply[64];
  int count;
  if (rc >= 0) count = snprintf(reply, sizeof reply, "ok %x\n", rc);
  else count = snprintf(reply, sizeof reply, "fail %x\n", rc);
  if (count > 0) write(STDOUT_FILENO, reply, (size_t)count);
  return rc < 0;
}
